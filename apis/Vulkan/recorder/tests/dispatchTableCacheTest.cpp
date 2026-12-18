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

#include <algorithm>
#include <array>
#include <atomic>
#include <barrier>
#include <chrono>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <deque>
#include <exception>
#include <mutex>
#include <optional>
#include <random>
#include <shared_mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace {

int g_Failures = 0;
std::mutex g_FailuresMutex;

void Check(bool condition, const char* what) {
  if (!condition) {
    std::lock_guard lock(g_FailuresMutex);
    std::printf("FAIL: %s\n", what);
    ++g_Failures;
  }
}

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

void TestHitAndMiss() {
  Tables tables;
  tables.CreateDevice(Key(1), 1);
  tables.CreateDevice(Key(2), 2);

  Check(tables.Cache.Find(Key(1)) == nullptr, "hit and miss: nothing is cached before a lookup");
  Table* first = tables.Get(Key(1));
  Check(first != nullptr && first->Device == 1, "hit and miss: the lookup gives the map's table");
  Check(tables.Cache.Find(Key(1)) == first, "hit and miss: the lookup is cached");
  Check(tables.Cache.Find(Key(2)) == nullptr, "hit and miss: another key misses");
  Check(tables.Get(Key(3)) == nullptr, "hit and miss: an unknown key is not found");
  Check(tables.Cache.Find(Key(1)) == first, "hit and miss: a failed lookup keeps the cached one");

  Table* second = tables.Get(Key(2));
  Check(second != nullptr && second->Device == 2, "hit and miss: the second key's table");
  Check(tables.Cache.Find(Key(1)) == nullptr,
        "hit and miss: a thread remembers only its last table");
}

void TestRecreateDeviceOnSameThread() {
  Tables tables;
  tables.CreateDevice(Key(1), 1);
  Table* first = tables.Get(Key(1));
  Check(first != nullptr && first->Device == 1, "same thread: the first device's table");

  // The new device gets the dispatch key of the destroyed one.
  tables.CreateDevice(Key(1), 2);
  Check(tables.Cache.Find(Key(1)) == nullptr, "same thread: creating a device drops the cache");
  Check(tables.MatchesMap(Key(1)) && tables.Device(Key(1)) == 2,
        "same thread: the reused key gives the new device's table");
  Check(first != nullptr && first->Device == 1 && first->IsWhole(),
        "same thread: the table found before stays as it was");
}

void TestRecreateDeviceOnOtherThread() {
  Tables tables;
  tables.CreateDevice(Key(1), 1);
  tables.CreateDevice(Key(2), 2);
  Table* first = tables.Get(Key(1));
  Check(first != nullptr && first->Device == 1, "other thread: the first device's table");

  std::thread([&tables] {
    Check(tables.Device(Key(2)) == 2, "other thread: its own lookup");
    tables.CreateDevice(Key(1), 3);
  }).join();

  Check(tables.Cache.Find(Key(1)) == nullptr,
        "other thread: a device created on another thread drops this thread's cache");
  Check(tables.MatchesMap(Key(1)) && tables.Device(Key(1)) == 3,
        "other thread: the reused key gives the new device's table");
  Check(first != nullptr && first->Device == 1 && first->IsWhole(),
        "other thread: the table found before stays as it was");

  std::thread([&tables] {
    Check(tables.Cache.Find(Key(1)) == nullptr, "other thread: caches are per thread");
    tables.CreateDevice(Key(1), 4);
  }).join();
  Check(tables.MatchesMap(Key(1)) && tables.Device(Key(1)) == 4,
        "other thread: a table replaced by another thread is found again");
}

void TestAliasSharesDeviceTable() {
  Tables tables;
  tables.CreateDevice(Key(1), 1);
  Table* device = tables.Get(Key(1));
  tables.AliasDevice(Key(2), Key(1));
  Check(device != nullptr && tables.Get(Key(2)) == device,
        "alias: a queue gets the table of its device");
  tables.AliasDevice(Key(2), Key(1));
  Check(tables.Get(Key(2)) == device, "alias: aliasing the same queue again keeps the table");
}

void TestNewCacheAtSameAddress() {
  std::optional<Tables> tables;
  tables.emplace();
  tables->CreateDevice(Key(1), 1);
  Check(tables->Device(Key(1)) == 1, "new cache: the first table");
  tables.reset();

  tables.emplace();
  Check(tables->Cache.Find(Key(1)) == nullptr,
        "new cache: a cache does not hit the entries of an earlier one");
  tables->CreateDevice(Key(1), 2);
  Check(tables->Device(Key(1)) == 2, "new cache: its own table");
}

// Both caches have the same table type, so a thread has one entry for both.
void TestCachesOfOneTypeStayApart() {
  Tables first;
  Tables second;
  first.CreateDevice(Key(1), 1);
  second.CreateDevice(Key(1), 2);
  Check(first.Device(Key(1)) == 1, "two caches: the first cache's table");
  Check(second.Cache.Find(Key(1)) == nullptr,
        "two caches: a cache does not hit the entry another cache stored");
  Check(second.Device(Key(1)) == 2, "two caches: the second cache's table");
  Check(first.Cache.Find(Key(1)) == nullptr,
        "two caches: the first cache does not hit the entry of the second");
  Check(first.Device(Key(1)) == 1, "two caches: the first cache's table again");
}

// A cached lookup must not wait for a thread that holds the exclusive lock.
void TestHitTakesNoLock() {
  Tables tables;
  tables.CreateDevice(Key(1), 1);

  std::mutex mutex;
  std::condition_variable changed;
  bool cached = false;
  bool locked = false;
  bool done = false;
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
    const bool finished = changed.wait_for(lock, std::chrono::seconds(10), [&] { return done; });
    Check(finished, "no lock: a cached lookup finishes while the tables are locked");
  }
  reader.join();
  Check(found != nullptr && found->Device == 1, "no lock: the cached lookup gives the table");
}

// Threads call through the tables of a device and its queue while another thread creates devices
// with the same dispatch key and aliases the queue again.
void TestReadersSeeWholeTables() {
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
  Check(total == 0, "readers: every table read through the cache is whole");
  Check(tables.Device(Key(2)) == changeCount, "readers: the queue has the last device's table");
}

// Threads look up all devices, then one thread creates a device or aliases a queue for some of
// the keys, then all threads check their lookups against the map, for many rounds.
void TestThreadsAgreeWithMap() {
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
  Check(total == 0, "threads: every lookup gives the table the map holds");
}

} // namespace

int main() {
  try {
    TestHitAndMiss();
    TestRecreateDeviceOnSameThread();
    TestRecreateDeviceOnOtherThread();
    TestAliasSharesDeviceTable();
    TestNewCacheAtSameAddress();
    TestCachesOfOneTypeStayApart();
    TestHitTakesNoLock();
    TestReadersSeeWholeTables();
    TestThreadsAgreeWithMap();
  } catch (const std::exception& e) {
    std::printf("FAIL: exception %s\n", e.what());
    return 1;
  }
  if (g_Failures != 0) {
    std::printf("%d check(s) failed\n", g_Failures);
    return 1;
  }
  std::printf("All dispatch table cache tests passed\n");
  return 0;
}
