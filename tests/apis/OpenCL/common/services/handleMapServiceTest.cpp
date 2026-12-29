// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "handleMapService.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <cstdint>
#include <stdexcept>
#include <thread>
#include <vector>

// Tests the mapping between handles and keys, in both directions, without an OpenCL driver.
// The handles are made-up addresses; the service never reads through them.

namespace gits::opencl {

namespace {

template <typename T>
T Handle(uintptr_t address) {
  return reinterpret_cast<T>(address);
}

TEST_CASE("OpenCL handle map service: keys", "[OpenCL][handleMapService]") {
  auto& handleMap = HandleMapService::Get();
  const cl_mem buffer = Handle<cl_mem>(0x1000);
  UNSCOPED_INFO("a handle that was never mapped has no key");
  CHECK(handleMap.TryGetKey(buffer) == 0);
  UNSCOPED_INFO("a null handle has no key");
  CHECK(handleMap.TryGetKey(Handle<cl_mem>(0)) == 0);

  handleMap.SetKey(buffer, 7);
  UNSCOPED_INFO("a mapped handle has its key");
  CHECK(handleMap.TryGetKey(buffer) == 7);
  handleMap.SetKey(buffer, 8);
  UNSCOPED_INFO("a new object at the address takes the place of the earlier one");
  CHECK(handleMap.TryGetKey(buffer) == 8);

  UNSCOPED_INFO("a mapped handle keeps its key");
  CHECK(handleMap.GetOrSetKey(buffer, 9) == 8);
  const cl_mem other = Handle<cl_mem>(0x2000);
  UNSCOPED_INFO("a handle that is not mapped gets the key offered");
  CHECK((handleMap.GetOrSetKey(other, 9) == 9 && handleMap.TryGetKey(other) == 9));

  handleMap.RemoveHandle(buffer, 7);
  UNSCOPED_INFO("the mapping of a later object stays when an earlier one ends");
  CHECK(handleMap.TryGetKey(buffer) == 8);
  handleMap.RemoveHandle(buffer, 8);
  UNSCOPED_INFO("the mapping of an object that ended is removed");
  CHECK(handleMap.TryGetKey(buffer) == 0);
  handleMap.RemoveHandle(buffer, 8);
  UNSCOPED_INFO("removing a handle that is not mapped changes nothing");
  CHECK((handleMap.TryGetKey(buffer) == 0 && handleMap.TryGetKey(other) == 9));
  handleMap.RemoveHandle(other, 9);
}

TEST_CASE("OpenCL handle map service: types", "[OpenCL][handleMapService]") {
  auto& handleMap = HandleMapService::Get();
  // A driver can use the address of a memory object that ended for a sampler.
  const uintptr_t address = 0x3000;
  handleMap.SetKey(Handle<cl_mem>(address), 21);
  UNSCOPED_INFO("a handle is not taken for an object of another type at its address");
  CHECK(handleMap.TryGetKey(Handle<cl_sampler>(address)) == 0);
  handleMap.SetKey(Handle<cl_sampler>(address), 22);
  UNSCOPED_INFO("the handles of each type have keys of their own");
  CHECK((handleMap.TryGetKey(Handle<cl_mem>(address)) == 21 &&
         handleMap.TryGetKey(Handle<cl_sampler>(address)) == 22));
  handleMap.RemoveHandle(Handle<cl_sampler>(address), 22);
  UNSCOPED_INFO("removing a handle leaves the one of another type");
  CHECK(handleMap.TryGetKey(Handle<cl_mem>(address)) == 21);
  handleMap.RemoveHandle(Handle<cl_mem>(address), 21);
}

// Threads that come across one object at the same time agree on its key.
TEST_CASE("OpenCL handle map service: first sight from threads", "[OpenCL][handleMapService]") {
  constexpr unsigned THREADS = 8;
  constexpr unsigned OBJECTS = 2000;
  auto& handleMap = HandleMapService::Get();
  std::vector<std::vector<GITSKey>> seen(THREADS, std::vector<GITSKey>(OBJECTS));
  std::vector<std::thread> threads;
  for (unsigned thread = 0; thread < THREADS; ++thread) {
    threads.emplace_back([&, thread] {
      for (unsigned object = 0; object < OBJECTS; ++object) {
        const GITSKey offered = 1000000 + uint64_t{object} * THREADS + thread;
        seen[thread][object] =
            handleMap.GetOrSetKey(Handle<cl_device_id>(0x100000 + object * 16), offered);
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  for (unsigned object = 0; object < OBJECTS; ++object) {
    CAPTURE(object);
    for (unsigned thread = 1; thread < THREADS; ++thread) {
      CAPTURE(thread);
      REQUIRE(seen[thread][object] == seen[0][object]);
    }
    const auto device = Handle<cl_device_id>(0x100000 + object * 16);
    REQUIRE(handleMap.TryGetKey(device) == seen[0][object]);
  }
}

// One thread creates objects at an address a driver uses again and again, while others
// report the end of the objects that were there before.
TEST_CASE("OpenCL handle map service: address reuse from threads", "[OpenCL][handleMapService]") {
  constexpr unsigned ROUNDS = 20000;
  auto& handleMap = HandleMapService::Get();
  const cl_event event = Handle<cl_event>(0x5000);
  std::atomic<GITSKey> current{0};
  std::atomic<bool> done{false};
  std::atomic<unsigned> lost{0};
  std::vector<std::thread> enders;
  for (unsigned thread = 0; thread < 4; ++thread) {
    enders.emplace_back([&] {
      while (!done.load()) {
        const GITSKey key = current.load();
        // Every object before the current one has ended.
        for (GITSKey earlier = key > 4 ? key - 4 : 1; earlier < key; ++earlier) {
          handleMap.RemoveHandle(event, earlier);
        }
      }
    });
  }
  for (GITSKey key = 1; key <= ROUNDS; ++key) {
    handleMap.SetKey(event, key);
    current.store(key);
    if (handleMap.TryGetKey(event) != key) {
      ++lost;
    }
  }
  done.store(true);
  for (std::thread& thread : enders) {
    thread.join();
  }
  UNSCOPED_INFO("the end of an earlier object never removes the mapping of the one at its address");
  CHECK((lost.load() == 0 && handleMap.TryGetKey(event) == ROUNDS));
  handleMap.RemoveHandle(event, ROUNDS);
}

// What the player keeps: the handle each key names in its process.
TEST_CASE("OpenCL handle map service: handles", "[OpenCL][handleMapService]") {
  auto& handleMap = HandleMapService::Get();
  UNSCOPED_INFO("the key 0 names no object");
  CHECK(handleMap.GetHandle<cl_mem>(0) == nullptr);
  UNSCOPED_INFO("a key no command returned an object for is refused");
  CHECK_THROWS_AS(handleMap.GetHandle<cl_mem>(31), std::runtime_error);

  handleMap.SetHandle(31, Handle<cl_mem>(0x6000));
  handleMap.SetHandle(32, Handle<cl_sampler>(0x6000));
  UNSCOPED_INFO("a key names the handle it was given");
  CHECK((handleMap.GetHandle<cl_mem>(31) == Handle<cl_mem>(0x6000) &&
         handleMap.GetHandle<cl_sampler>(32) == Handle<cl_sampler>(0x6000)));
  handleMap.SetHandle(31, Handle<cl_mem>(0x7000));
  UNSCOPED_INFO("a key given a handle again names the later one");
  CHECK(handleMap.GetHandle<cl_mem>(31) == Handle<cl_mem>(0x7000));
  UNSCOPED_INFO("the handles of keys are apart from the keys of handles");
  CHECK(handleMap.TryGetKey(Handle<cl_mem>(0x7000)) == 0);
}

// An object known both ways, as the buffer of a sub-buffer is in the recorder.
TEST_CASE("OpenCL handle map service: remove key", "[OpenCL][handleMapService]") {
  auto& handleMap = HandleMapService::Get();
  const cl_mem buffer = Handle<cl_mem>(0x8000);
  handleMap.SetKey(buffer, 41);
  handleMap.SetHandle(41, buffer);
  handleMap.RemoveKey<cl_mem>(41);
  INFO("removing a key removes its mapping both ways");
  CHECK_THROWS_AS(handleMap.GetHandle<cl_mem>(41), std::runtime_error);
  CHECK(handleMap.TryGetKey(buffer) == 0);

  handleMap.SetKey(buffer, 43);
  handleMap.SetHandle(42, buffer);
  handleMap.RemoveKey<cl_mem>(42);
  UNSCOPED_INFO("removing a key leaves the mapping of a later object at the address");
  CHECK(handleMap.TryGetKey(buffer) == 43);
  handleMap.RemoveHandle(buffer, 43);
  handleMap.RemoveKey<cl_mem>(44);
}

} // namespace
} // namespace gits::opencl
