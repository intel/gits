// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "handleMapService.h"

#include <atomic>
#include <cstdint>
#include <iostream>
#include <stdexcept>
#include <thread>
#include <vector>

// Tests the mapping between handles and keys, in both directions, without an OpenCL driver.
// The handles are made-up addresses; the service never reads through them.

namespace gits::opencl {

namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

template <typename T>
T Handle(uintptr_t address) {
  return reinterpret_cast<T>(address);
}

void TestKeys() {
  auto& handleMap = HandleMapService::Get();
  const cl_mem buffer = Handle<cl_mem>(0x1000);
  Check("a handle that was never mapped has no key", handleMap.TryGetKey(buffer) == 0);
  Check("a null handle has no key", handleMap.TryGetKey(Handle<cl_mem>(0)) == 0);

  handleMap.SetKey(buffer, 7);
  Check("a mapped handle has its key", handleMap.TryGetKey(buffer) == 7);
  handleMap.SetKey(buffer, 8);
  Check("a new object at the address takes the place of the earlier one",
        handleMap.TryGetKey(buffer) == 8);

  Check("a mapped handle keeps its key", handleMap.GetOrSetKey(buffer, 9) == 8);
  const cl_mem other = Handle<cl_mem>(0x2000);
  Check("a handle that is not mapped gets the key offered",
        handleMap.GetOrSetKey(other, 9) == 9 && handleMap.TryGetKey(other) == 9);

  handleMap.RemoveHandle(buffer, 7);
  Check("the mapping of a later object stays when an earlier one ends",
        handleMap.TryGetKey(buffer) == 8);
  handleMap.RemoveHandle(buffer, 8);
  Check("the mapping of an object that ended is removed", handleMap.TryGetKey(buffer) == 0);
  handleMap.RemoveHandle(buffer, 8);
  Check("removing a handle that is not mapped changes nothing",
        handleMap.TryGetKey(buffer) == 0 && handleMap.TryGetKey(other) == 9);
  handleMap.RemoveHandle(other, 9);
}

void TestTypes() {
  auto& handleMap = HandleMapService::Get();
  // A driver can use the address of a memory object that ended for a sampler.
  const uintptr_t address = 0x3000;
  handleMap.SetKey(Handle<cl_mem>(address), 21);
  Check("a handle is not taken for an object of another type at its address",
        handleMap.TryGetKey(Handle<cl_sampler>(address)) == 0);
  handleMap.SetKey(Handle<cl_sampler>(address), 22);
  Check("the handles of each type have keys of their own",
        handleMap.TryGetKey(Handle<cl_mem>(address)) == 21 &&
            handleMap.TryGetKey(Handle<cl_sampler>(address)) == 22);
  handleMap.RemoveHandle(Handle<cl_sampler>(address), 22);
  Check("removing a handle leaves the one of another type",
        handleMap.TryGetKey(Handle<cl_mem>(address)) == 21);
  handleMap.RemoveHandle(Handle<cl_mem>(address), 21);
}

// Threads that come across one object at the same time agree on its key.
void TestFirstSightFromThreads() {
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
  bool agreed = true;
  for (unsigned object = 0; object < OBJECTS; ++object) {
    for (unsigned thread = 1; thread < THREADS; ++thread) {
      agreed = agreed && seen[thread][object] == seen[0][object];
    }
    agreed = agreed &&
             handleMap.TryGetKey(Handle<cl_device_id>(0x100000 + object * 16)) == seen[0][object];
  }
  Check("threads that see an object first at the same time agree on its key", agreed);
}

// One thread creates objects at an address a driver uses again and again, while others
// report the end of the objects that were there before.
void TestAddressReuseFromThreads() {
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
  Check("the end of an earlier object never removes the mapping of the one at its address",
        lost.load() == 0 && handleMap.TryGetKey(event) == ROUNDS);
  handleMap.RemoveHandle(event, ROUNDS);
}

// What the player keeps: the handle each key names in its process.
void TestHandles() {
  auto& handleMap = HandleMapService::Get();
  Check("the key 0 names no object", handleMap.GetHandle<cl_mem>(0) == nullptr);
  bool refused = false;
  try {
    handleMap.GetHandle<cl_mem>(31);
  } catch (const std::runtime_error&) {
    refused = true;
  }
  Check("a key no command returned an object for is refused", refused);

  handleMap.SetHandle(31, Handle<cl_mem>(0x6000));
  handleMap.SetHandle(32, Handle<cl_sampler>(0x6000));
  Check("a key names the handle it was given",
        handleMap.GetHandle<cl_mem>(31) == Handle<cl_mem>(0x6000) &&
            handleMap.GetHandle<cl_sampler>(32) == Handle<cl_sampler>(0x6000));
  handleMap.SetHandle(31, Handle<cl_mem>(0x7000));
  Check("a key given a handle again names the later one",
        handleMap.GetHandle<cl_mem>(31) == Handle<cl_mem>(0x7000));
  Check("the handles of keys are apart from the keys of handles",
        handleMap.TryGetKey(Handle<cl_mem>(0x7000)) == 0);
}

// An object known both ways, as the buffer of a sub-buffer is in the recorder.
void TestRemoveKey() {
  auto& handleMap = HandleMapService::Get();
  const cl_mem buffer = Handle<cl_mem>(0x8000);
  handleMap.SetKey(buffer, 41);
  handleMap.SetHandle(41, buffer);
  handleMap.RemoveKey<cl_mem>(41);
  bool refused = false;
  try {
    handleMap.GetHandle<cl_mem>(41);
  } catch (const std::runtime_error&) {
    refused = true;
  }
  Check("removing a key removes its mapping both ways",
        handleMap.TryGetKey(buffer) == 0 && refused);

  handleMap.SetKey(buffer, 43);
  handleMap.SetHandle(42, buffer);
  handleMap.RemoveKey<cl_mem>(42);
  Check("removing a key leaves the mapping of a later object at the address",
        handleMap.TryGetKey(buffer) == 43);
  handleMap.RemoveHandle(buffer, 43);
  handleMap.RemoveKey<cl_mem>(44);
}

} // namespace
} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  TestKeys();
  TestTypes();
  TestFirstSightFromThreads();
  TestAddressReuseFromThreads();
  TestHandles();
  TestRemoveKey();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All handle map tests passed" << std::endl;
  return 0;
}
