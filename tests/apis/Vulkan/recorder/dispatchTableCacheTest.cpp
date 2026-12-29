// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Host-only tests for the per-thread dispatch table cache of the recorder. A stale table would
// send the calls of a new device to the functions of a destroyed one, so a lookup through the
// cache must always give the table the map holds.

#include "dispatchTableCache.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <deque>
#include <mutex>
#include <optional>
#include <random>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

using gits::vulkan::DispatchTableCache;

struct Table {
  int Device{};
  std::array<int, 64> Functions{};

  bool IsWhole() const {
    return std::ranges::all_of(Functions, [this](int function) { return function == Device; });
  }
};

// The device tables and their cache as CaptureManager uses them.
struct Tables {
  std::shared_mutex Mutex;
  std::unordered_map<void*, Table*> Map;
  std::deque<Table> Loaded;
  DispatchTableCache<Table> Cache;

  // As CaptureManager::GetDeviceDispatchTable, with null for an unknown key.
  Table* Get(void* dispatchKey) {
    if (Table* table = Cache.Find(dispatchKey)) {
      return table;
    }
    std::shared_lock lock(Mutex);
    auto it = Map.find(dispatchKey);
    if (it == Map.end()) {
      return nullptr;
    }
    Cache.Store(dispatchKey, *it->second);
    return it->second;
  }

  // The device of the table a lookup gives, -1 for none.
  int Device(void* dispatchKey) {
    Table* table = Get(dispatchKey);
    return table != nullptr ? table->Device : -1;
  }

  // As CaptureManager::LoadDeviceFunctions when a device is created. A dispatch key in use again
  // after its device was destroyed gets a new table.
  void CreateDevice(void* dispatchKey, int device) {
    std::unique_lock lock(Mutex);
    Table& table = Loaded.emplace_back(Table{device});
    table.Functions.fill(device);
    Map[dispatchKey] = &table;
    Cache.Invalidate();
  }

  // As CaptureManager::AliasDeviceDispatchTable: the key of a queue gets the table of its device.
  void AliasDevice(void* dispatchKey, void* deviceDispatchKey) {
    std::unique_lock lock(Mutex);
    Map[dispatchKey] = Map.at(deviceDispatchKey);
    Cache.Invalidate();
  }

  bool MatchesMap(void* dispatchKey) {
    Table* table = Get(dispatchKey);
    std::shared_lock lock(Mutex);
    auto it = Map.find(dispatchKey);
    return table == (it == Map.end() ? nullptr : it->second);
  }
};

void* Key(uintptr_t value) {
  return reinterpret_cast<void*>(value * 64);
}

TEST_CASE("Dispatch cache remembers the last successful lookup", "[Vulkan][dispatchTableCache]") {
  Tables tables;
  tables.CreateDevice(Key(1), 1);
  tables.CreateDevice(Key(2), 2);

  UNSCOPED_INFO("hit and miss: nothing is cached before a lookup");
  CHECK(tables.Cache.Find(Key(1)) == nullptr);
  Table* first = tables.Get(Key(1));
  UNSCOPED_INFO("hit and miss: the lookup gives the map's table");
  CHECK((first != nullptr && first->Device == 1));
  UNSCOPED_INFO("hit and miss: the lookup is cached");
  CHECK(tables.Cache.Find(Key(1)) == first);
  UNSCOPED_INFO("hit and miss: another key misses");
  CHECK(tables.Cache.Find(Key(2)) == nullptr);
  UNSCOPED_INFO("hit and miss: an unknown key is not found");
  CHECK(tables.Get(Key(3)) == nullptr);
  UNSCOPED_INFO("hit and miss: a failed lookup keeps the cached one");
  CHECK(tables.Cache.Find(Key(1)) == first);

  Table* second = tables.Get(Key(2));
  UNSCOPED_INFO("hit and miss: the second key's table");
  CHECK((second != nullptr && second->Device == 2));
  UNSCOPED_INFO("hit and miss: a thread remembers only its last table");
  CHECK(tables.Cache.Find(Key(1)) == nullptr);
}

TEST_CASE("Recreating a device invalidates the local dispatch cache",
          "[Vulkan][dispatchTableCache]") {
  Tables tables;
  tables.CreateDevice(Key(1), 1);
  Table* first = tables.Get(Key(1));
  UNSCOPED_INFO("same thread: the first device's table");
  CHECK((first != nullptr && first->Device == 1));

  // The new device gets the dispatch key of the destroyed one.
  tables.CreateDevice(Key(1), 2);
  UNSCOPED_INFO("same thread: creating a device drops the cache");
  CHECK(tables.Cache.Find(Key(1)) == nullptr);
  UNSCOPED_INFO("same thread: the reused key gives the new device's table");
  CHECK((tables.MatchesMap(Key(1)) && tables.Device(Key(1)) == 2));
  UNSCOPED_INFO("same thread: the table found before stays as it was");
  CHECK((first != nullptr && first->Device == 1 && first->IsWhole()));
}

TEST_CASE("Recreating a device invalidates other threads' dispatch caches",
          "[Vulkan][dispatchTableCache]") {
  Tables tables;
  tables.CreateDevice(Key(1), 1);
  tables.CreateDevice(Key(2), 2);
  Table* first = tables.Get(Key(1));
  UNSCOPED_INFO("other thread: the first device's table");
  CHECK((first != nullptr && first->Device == 1));

  int otherDevice = -1;
  std::thread([&tables, &otherDevice] {
    otherDevice = tables.Device(Key(2));
    tables.CreateDevice(Key(1), 3);
  }).join();
  UNSCOPED_INFO("other thread: its own lookup");
  CHECK(otherDevice == 2);

  UNSCOPED_INFO("other thread: a device created on another thread drops this thread's cache");
  CHECK(tables.Cache.Find(Key(1)) == nullptr);
  UNSCOPED_INFO("other thread: the reused key gives the new device's table");
  CHECK((tables.MatchesMap(Key(1)) && tables.Device(Key(1)) == 3));
  UNSCOPED_INFO("other thread: the table found before stays as it was");
  CHECK((first != nullptr && first->Device == 1 && first->IsWhole()));

  Table* otherCachedTable = nullptr;
  std::thread([&tables, &otherCachedTable] {
    otherCachedTable = tables.Cache.Find(Key(1));
    tables.CreateDevice(Key(1), 4);
  }).join();
  UNSCOPED_INFO("other thread: caches are per thread");
  CHECK(otherCachedTable == nullptr);
  UNSCOPED_INFO("other thread: a table replaced by another thread is found again");
  CHECK((tables.MatchesMap(Key(1)) && tables.Device(Key(1)) == 4));
}

TEST_CASE("Queue aliases share the device dispatch table", "[Vulkan][dispatchTableCache]") {
  Tables tables;
  tables.CreateDevice(Key(1), 1);
  Table* device = tables.Get(Key(1));
  tables.AliasDevice(Key(2), Key(1));
  UNSCOPED_INFO("alias: a queue gets the table of its device");
  CHECK((device != nullptr && tables.Get(Key(2)) == device));
  tables.AliasDevice(Key(2), Key(1));
  UNSCOPED_INFO("alias: aliasing the same queue again keeps the table");
  CHECK(tables.Get(Key(2)) == device);
}

TEST_CASE("Reusing a cache address does not revive the old dispatch entry",
          "[Vulkan][dispatchTableCache]") {
  std::optional<Tables> tables;
  tables.emplace();
  tables->CreateDevice(Key(1), 1);
  UNSCOPED_INFO("new cache: the first table");
  CHECK(tables->Device(Key(1)) == 1);
  tables.reset();

  tables.emplace();
  UNSCOPED_INFO("new cache: a cache does not hit the entries of an earlier one");
  CHECK(tables->Cache.Find(Key(1)) == nullptr);
  tables->CreateDevice(Key(1), 2);
  UNSCOPED_INFO("new cache: its own table");
  CHECK(tables->Device(Key(1)) == 2);
}

// Both caches have the same table type, so a thread has one entry for both.
TEST_CASE("Dispatch caches of the same table type stay independent",
          "[Vulkan][dispatchTableCache]") {
  Tables first;
  Tables second;
  first.CreateDevice(Key(1), 1);
  second.CreateDevice(Key(1), 2);
  UNSCOPED_INFO("two caches: the first cache's table");
  CHECK(first.Device(Key(1)) == 1);
  UNSCOPED_INFO("two caches: a cache does not hit the entry another cache stored");
  CHECK(second.Cache.Find(Key(1)) == nullptr);
  UNSCOPED_INFO("two caches: the second cache's table");
  CHECK(second.Device(Key(1)) == 2);
  UNSCOPED_INFO("two caches: the first cache does not hit the entry of the second");
  CHECK(first.Cache.Find(Key(1)) == nullptr);
  UNSCOPED_INFO("two caches: the first cache's table again");
  CHECK(first.Device(Key(1)) == 1);
}

// A cached lookup must not wait for a thread that holds the exclusive lock.
TEST_CASE("A dispatch cache hit takes no table lock", "[Vulkan][dispatchTableCache]") {
  Tables tables;
  tables.CreateDevice(Key(1), 1);

  std::mutex mutex;
  std::condition_variable changed;
  bool cached = false;
  bool locked = false;
  bool done = false;
  bool finished = false;
  Table* found = nullptr;
  std::thread reader([&] {
    tables.Get(Key(1));
    std::unique_lock lock(mutex);
    cached = true;
    changed.notify_all();
    changed.wait(lock, [&] { return locked; });
    lock.unlock();
    Table* table = tables.Get(Key(1));
    lock.lock();
    found = table;
    done = true;
    changed.notify_all();
  });

  {
    std::unique_lock lock(mutex);
    changed.wait(lock, [&] { return cached; });
    lock.unlock();
    std::unique_lock tablesLock(tables.Mutex);
    lock.lock();
    locked = true;
    changed.notify_all();
    finished = changed.wait_for(lock, std::chrono::seconds(10), [&] { return done; });
  }
  reader.join();
  UNSCOPED_INFO("no lock: a cached lookup finishes while the tables are locked");
  CHECK(finished);
  UNSCOPED_INFO("no lock: the cached lookup gives the table");
  CHECK((found != nullptr && found->Device == 1));
}

// Threads call through the tables of a device and its queue while another thread creates devices
// with the same dispatch key and aliases the queue again.
TEST_CASE("Concurrent dispatch readers see complete tables", "[Vulkan][dispatchTableCache]") {
  constexpr int readerCount = 3;
  constexpr int changeCount = 2000;
  Tables tables;
  tables.CreateDevice(Key(1), 0);
  tables.AliasDevice(Key(2), Key(1));

  std::atomic<bool> stop{false};
  std::vector<int> torn(readerCount);
  std::vector<std::thread> readers;
  for (int reader = 0; reader < readerCount; ++reader) {
    readers.emplace_back([&, reader] {
      while (!stop.load(std::memory_order_relaxed)) {
        for (void* key : {Key(1), Key(2)}) {
          const Table* table = tables.Get(key);
          torn[reader] += table != nullptr && table->IsWhole() ? 0 : 1;
        }
      }
    });
  }
  for (int device = 1; device <= changeCount; ++device) {
    tables.CreateDevice(Key(1), device);
    tables.AliasDevice(Key(2), Key(1));
  }
  stop = true;
  for (std::thread& reader : readers) {
    reader.join();
  }
  int total = 0;
  for (int count : torn) {
    total += count;
  }
  UNSCOPED_INFO("readers: every table read through the cache is whole");
  CHECK(total == 0);
  UNSCOPED_INFO("readers: the queue has the last device's table");
  CHECK(tables.Device(Key(2)) == changeCount);
}

// Threads look up all devices, then one thread creates a device or aliases a queue for some of
// the keys, then all threads check their lookups against the map, for many rounds.
TEST_CASE("Dispatch lookups agree with the map after concurrent changes",
          "[Vulkan][dispatchTableCache]") {
  constexpr int threadCount = 4;
  constexpr int keyCount = 8;
  constexpr int roundCount = 2000;
  Tables tables;
  for (int key = 0; key < keyCount; ++key) {
    tables.CreateDevice(Key(key + 1), key);
  }

  std::barrier sync(threadCount);
  std::vector<int> mismatches(threadCount);
  std::vector<std::thread> threads;
  for (int thread = 0; thread < threadCount; ++thread) {
    threads.emplace_back([&, thread] {
      std::mt19937 random(thread + 1);
      int device = keyCount * (thread + 1) * roundCount;
      for (int round = 0; round < roundCount; ++round) {
        for (int i = 0; i < keyCount; ++i) {
          void* key = Key(random() % keyCount + 1);
          mismatches[thread] += tables.MatchesMap(key) ? 0 : 1;
        }
        sync.arrive_and_wait();
        if (round % threadCount == thread) {
          void* key = Key(random() % keyCount + 1);
          if (random() % 2 == 0) {
            tables.CreateDevice(key, ++device);
          } else {
            tables.AliasDevice(key, Key(random() % keyCount + 1));
          }
        }
        sync.arrive_and_wait();
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  int total = 0;
  for (int count : mismatches) {
    total += count;
  }
  UNSCOPED_INFO("threads: every lookup gives the table the map holds");
  CHECK(total == 0);
}

} // namespace
