// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "customArguments.h"
#include "externalHandleCapture.h"
#include "externalHandleService.h"
#include "handleKeyService.h"
#include "usmMemoryService.h"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include "recorderWrappers.h"
#include "usmListWrites.h"
#include "usmMemoryCapture.h"
#endif

// Tests what the recorder keeps about what the host wrote to host and shared memory, the
// objects kernel arguments are and the exports of imported Windows handles, without a Level Zero
// driver and without a stream. Markers, kernels and handles are made-up numbers; nothing reads
// through them.

namespace gits::levelzero {

#ifdef _WIN32
// This test has no capture manager or stream keys to recover.
void SkipUnrecordedCommandKeys(const char*) noexcept {}
#endif

namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;

// A driver whose markers are numbers: a marker has ended once the test says so, and the markers
// the service released are kept.
struct FakeUsmDriver {
  uint64_t NextKey = 1;
  uintptr_t NextMarker = 1000;
  // The timeline of each marker.
  std::map<uintptr_t, Timeline> Timelines;
  std::map<uintptr_t, bool> Ended;
  std::set<uintptr_t> Released;
  bool RefuseMarkers{};
  // Allocations the driver moved to a device and protects, by address.
  std::set<uint64_t> Protected;
  // The reads of protected memory through a device, which copy the memory of the test.
  size_t DeviceReads{};
  bool FailDeviceReads{};
  // The values that are addresses of allocations.
  std::set<uint64_t> Addresses;

  UsmDriver Get() {
    UsmDriver driver;
    driver.CreateCommandKey = [this] { return NextKey++; };
    driver.AddMarker = [this](Timeline timeline) -> Marker {
      if (RefuseMarkers) {
        return nullptr;
      }
      const uintptr_t marker = NextMarker++;
      Timelines[marker] = timeline;
      return reinterpret_cast<Marker>(marker);
    };
    driver.Ended = [this](Marker marker) { return Ended[Id(marker)]; };
    driver.ReleaseMarker = [this](Marker marker) { Released.insert(Id(marker)); };
    driver.Readable = [this](uint64_t address, size_t) { return !Protected.contains(address); };
    driver.ReadThroughDevice = [this](uint64_t address, uint8_t* destination, size_t size) {
      ++DeviceReads;
      if (FailDeviceReads) {
        return false;
      }
      std::memcpy(destination, reinterpret_cast<const uint8_t*>(address), size);
      return true;
    };
    driver.IsAddress = [this](uint64_t value) { return Addresses.contains(value); };
    return driver;
  }

  static uintptr_t Id(Marker marker) {
    return reinterpret_cast<uintptr_t>(marker);
  }
};

uint64_t AddressOf(const std::vector<uint8_t>& memory, size_t offset = 0) {
  return reinterpret_cast<uintptr_t>(memory.data()) + offset;
}

Reach At(uint64_t address) {
  return Reach{{address}};
}

using Spans = std::vector<std::pair<uint64_t, size_t>>;

// The offsets and sizes of the regions of `updates`, which hold one update.
Spans Regions(const std::vector<UsmMemoryService::Update>& updates) {
  Spans regions;
  if (updates.size() == 1) {
    for (const auto& region : updates[0].Regions) {
      regions.emplace_back(region.Offset, region.Size);
    }
  }
  return regions;
}

// The byte `index` of the region `region` of `update`.
uint8_t RegionByte(const UsmMemoryService::Update& update, size_t region, size_t index) {
  size_t at = index;
  for (size_t before = 0; before < region; ++before) {
    at += update.Regions[before].Size;
  }
  return update.Data.at(at);
}

void Free(UsmMemoryService& usm, uint64_t address) {
  usm.Freed(address, usm.AllocationAt(address));
}

void TestUsmPagesTheHostWrote() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(3 * PAGE + 100);
  usm.Allocated(AddressOf(memory), memory.size(), false);
  Check("zeroed memory has no update", usm.Capture(At(AddressOf(memory, 50))).empty());
  Check("an address after the allocation is in none",
        !usm.Contains(AddressOf(memory, memory.size())) && usm.Contains(AddressOf(memory)));

  memory[10] = 1;
  memory[2 * PAGE + 5] = 2;
  memory[3 * PAGE + 99] = 3;
  const auto updates = usm.Capture(At(AddressOf(memory, 50)));
  Check("each changed page is in the update, adjacent pages in one region",
        Regions(updates) == Spans{{0, PAGE}, {2 * PAGE, PAGE + 100}});
  Check("the update holds the bytes, the address of the allocation and a key",
        updates.size() == 1 && updates[0].Address == AddressOf(memory) &&
            RegionByte(updates[0], 0, 10) == 1 && RegionByte(updates[0], 1, PAGE + 99) == 3 &&
            updates[0].Key == 1);
  Check("pages are recorded once", usm.Capture(At(AddressOf(memory))).empty());

  Free(usm, AddressOf(memory));
  memory[0] = 4;
  Check("freed memory is not captured",
        usm.Capture(At(AddressOf(memory))).empty() && !usm.HasAllocations());

  // The driver may give out memory again without zeroing it.
  usm.Allocated(AddressOf(memory), memory.size(), false);
  Check("the pages of a new allocation that are not zero are in the first update",
        Regions(usm.Capture(At(AddressOf(memory)))) == Spans{{0, PAGE}, {2 * PAGE, PAGE + 100}});
}

void TestUsmDeviceWritesAreNotRecorded() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(2 * PAGE);
  usm.Allocated(AddressOf(memory), memory.size(), true);
  usm.SetKernelArg(5, 0, AddressOf(memory, 16));
  const auto kernel = [&] { return usm.KernelReach(5); };

  Check("commands that may write the memory get a marker on their timeline",
        usm.Written(kernel(), 1, true, false) && driver.Timelines[1000] == 1);
  memory[0] = 9;
  Check("memory a running kernel may write is not captured", usm.Capture(kernel()).empty());
  driver.Ended[1000] = true;
  usm.Waited();
  Check("the marker is released once it ended", driver.Released.contains(1000));
  Check("what the device wrote is not recorded", usm.Capture(kernel()).empty());
  memory[1] = 7;
  Check("what the host wrote after the wait is recorded alone",
        Regions(usm.Capture(kernel())) == Spans{{1, 1}});

  usm.Written(kernel(), 1, true, false);
  driver.Ended[1001] = true;
  memory[2] = 5;
  Check("a command found ended at a capture point wrote what changed",
        usm.Capture(kernel()).empty() && driver.Released.contains(1001));

  memory[3] = 6;
  Check("a command that ended before its call returned wrote what changed",
        usm.Written(At(AddressOf(memory, 3)), 1, true, true) &&
            usm.Capture(At(AddressOf(memory))).empty() && driver.NextMarker == 1002);

  usm.Written(kernel(), 1, true, false);
  usm.Written(kernel(), 1, true, false);
  Check("a marker that supersedes stands for the earlier ones of its timeline",
        driver.Released.contains(1002) && !driver.Released.contains(1003));
  usm.Written(kernel(), 2, false, false);
  usm.Written(kernel(), 2, false, false);
  Check("a marker that does not supersede stands for its commands only",
        !driver.Released.contains(1003) && !driver.Released.contains(1004) &&
            !driver.Released.contains(1005));
  driver.Ended[1005] = true;
  usm.Waited();
  memory[4] = 1;
  Check("memory stays pending until all its markers ended",
        driver.Released.contains(1005) && usm.Capture(kernel()).empty());
  Free(usm, AddressOf(memory));
  Check("freed memory releases its markers",
        driver.Released.contains(1003) && driver.Released.contains(1004));

  Check("memory the service does not keep needs no marker",
        usm.Written(At(0x10), 1, true, false) && driver.NextMarker == 1006);
  driver.RefuseMarkers = true;
  usm.Allocated(AddressOf(memory), memory.size(), true);
  Check("a refused marker is reported", !usm.Written(kernel(), 1, true, false));
}

void TestUsmWaitsOnSignals() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(2 * PAGE);
  usm.Allocated(AddressOf(memory), memory.size(), true);
  usm.SetKernelArg(5, 0, AddressOf(memory, 16));
  const auto kernel = [&] { return usm.KernelReach(5); };
  constexpr uint64_t EVENT = 0x7000;
  constexpr uint64_t FENCE = 0x7100;

  usm.Written(kernel(), 1, true, false, EVENT);
  memory[0] = 1;
  usm.Waited(EVENT + 1);
  Check("a wait on another event ends no command",
        usm.Capture(kernel()).empty() && !driver.Released.contains(1000));
  usm.Waited(EVENT);
  Check("a wait on the event the commands signal ends them before their marker",
        usm.Capture(kernel()).empty() && driver.Released.contains(1000));
  memory[1] = 2;
  Check("what the host wrote after the wait is recorded alone",
        Regions(usm.Capture(kernel())) == Spans{{1, 1}});

  usm.Written(kernel(), 1, true, false, EVENT);
  usm.SignalReset(EVENT);
  usm.Waited(EVENT);
  Check("a wait on an event reset since ends no command", !driver.Released.contains(1001));
  driver.Ended[1001] = true;
  usm.Waited();

  usm.Written(kernel(), 1, true, false, FENCE);
  driver.Ended[1002] = true;
  memory[2] = 3;
  Check("an ended marker is released while its fence was not waited for",
        usm.Capture(kernel()).empty() && driver.Released.contains(1002));

  usm.Written(kernel(), 2, false, false, FENCE);
  usm.Written(kernel(), 2, false, false, FENCE);
  usm.Waited(FENCE);
  Check("a wait ends only the latest commands that signal the fence",
        !driver.Released.contains(1003) && driver.Released.contains(1004) &&
            usm.Capture(kernel()).empty());
  Free(usm, AddressOf(memory));
}

void TestUsmWaitDuringSubmission() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  const auto reach = At(address);
  usm.Allocated(address, memory.size(), false);
  constexpr uint64_t EVENT = 0x7000;
  auto captured = usm.Resolve(reach);
  usm.Reserve(captured, EVENT);
  memory[0] = 1;
  std::promise<void> started;
  auto waiter = std::async(std::launch::async, [&] {
    started.set_value();
    usm.Waited(EVENT);
    memory[1] = 2;
  });
  started.get_future().wait();
  Check("a successful wait does not return before submission publishes its marker",
        waiter.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout);
  usm.Written(captured, 1, true, false);
  waiter.get();
  Check("a wait racing the submitter saves device results before the host writes",
        Regions(usm.Capture(reach)) == Spans{{1, 1}} && driver.Released.contains(1000));

  usm.Reserve(captured, EVENT);
  usm.Unreserve(captured);
  usm.Waited(EVENT);
  memory[2] = 3;
  Check("a failed submission cancels its signal and reservation",
        Regions(usm.Capture(reach)) == Spans{{2, 1}});

  usm.Reserve(captured, EVENT);
  usm.SignalReset(EVENT);
  auto next = usm.Resolve(reach);
  usm.Reserve(next, EVENT);
  usm.Written(next, 2, false, false);
  usm.Written(captured, 1, false, false);
  usm.Waited(EVENT);
  Check("a late post-hook cannot replace a reused event's marker",
        driver.Released.contains(1001) && !driver.Released.contains(1002));
  driver.Ended[1002] = true;
  usm.Waited();
}

void TestUsmScopedWaits() {
  for (const UsmScope scope : {UsmScope{7, 0}, UsmScope{0, 17}}) {
    FakeUsmDriver driver;
    UsmMemoryService usm(driver.Get());
    std::vector<uint8_t> memory(PAGE), other(PAGE);
    const auto reach = At(AddressOf(memory));
    usm.Allocated(AddressOf(memory), memory.size(), false);
    usm.Allocated(AddressOf(other), other.size(), false);
    auto captured = usm.Resolve(reach);
    usm.Reserve(captured, 99);
    usm.Submitting(captured, {7, 17});
    memory[0] = 1;
    auto unrelated = usm.Resolve(At(AddressOf(other)));
    usm.Reserve(unrelated);
    usm.Submitting(unrelated, {8, scope.Device ? 18u : 17u});
    const auto wait = usm.BeforeWait(scope);
    auto later = usm.Resolve(At(AddressOf(other)));
    usm.Reserve(later);
    usm.Submitting(later, {7, 17});

    std::promise<void> started;
    auto waiter = std::async(std::launch::async, [&] {
      started.set_value();
      usm.Waited(0, wait);
      memory[1] = 2;
    });
    started.get_future().wait();
    Check("a scoped wait accounts for work awaiting its post-hook",
          waiter.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout);
    usm.Written(captured, 1, false, false);
    Check("another scope or a later submission cannot delay the wait",
          waiter.wait_for(std::chrono::seconds(2)) == std::future_status::ready);
    usm.Unreserve(unrelated);
    usm.Unreserve(later);
    waiter.get();
    Check("the marker added after synchronization does not hide new host writes",
          Regions(usm.Capture(reach)) == Spans{{1, 1}} && driver.Released.contains(1000));

    usm.Reserve(captured);
    usm.Submitting(captured, {7, 17});
    usm.Written(captured, 1, true, false);
    usm.Waited(0, wait);
    Check("an old synchronization does not cover newer work", !driver.Released.contains(1001));
    usm.Waited(0, usm.BeforeWait(scope));
    Check("a later synchronization covers the new work", driver.Released.contains(1001));
  }
}

void TestUsmAppendEvents() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> first(PAGE), second(PAGE);
  const auto a = At(AddressOf(first));
  const auto b = At(AddressOf(second));
  usm.Allocated(AddressOf(first), first.size(), false);
  usm.Allocated(AddressOf(second), second.size(), false);
  constexpr uint64_t EVENT = 41, OTHER = 42, FENCE = 43;
  auto lists = usm.Resolve(b, {{EVENT, a}});
  usm.Reserve(lists, FENCE);
  first[0] = 1;
  usm.Waited(EVENT);
  first[1] = 2;
  second[0] = 3;
  usm.Written(lists, 1, false, false);
  Check("an early append wait survives late publication of the list marker",
        Regions(usm.Capture(a)) == Spans{{1, 1}} && usm.Capture(b).empty());
  first[2] = 4;
  usm.Waited(FENCE);
  second[1] = 5;
  Check("the fence refreshes only writers left in the list",
        Regions(usm.Capture(a)) == Spans{{2, 1}} && Regions(usm.Capture(b)) == Spans{{1, 1}} &&
            driver.Released.contains(1000));

  Reach both = a;
  both.Add(b);
  lists = usm.Resolve({}, {{EVENT, both}, {OTHER, b}});
  usm.Reserve(lists);
  usm.Written(lists, 1, false, false);
  first[3] = second[3] = 6;
  usm.Waited(EVENT);
  first[4] = second[4] = 7;
  Check("an append event cannot retire a second writer sharing the marker",
        Regions(usm.Capture(a)) == Spans{{4, 1}} && usm.Capture(b).empty() &&
            !driver.Released.contains(1001));
  usm.Waited(OTHER);
  second[5] = 8;
  Check("the last append wait saves the shared allocation and releases the marker",
        Regions(usm.Capture(b)) == Spans{{5, 1}} && driver.Released.contains(1001));

  lists = usm.Resolve({}, {{EVENT, a}});
  usm.Reserve(lists);
  first[6] = 9;
  usm.Waited(EVENT);
  first[7] = 10;
  usm.Written(lists, 2, false, true);
  Check("a synchronous list return does not overwrite an early event baseline",
        Regions(usm.Capture(a)) == Spans{{7, 1}});
}

// A barrier of a regular list ends after all commands before it, which its event tells.
void TestUsmBarrierEvents() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> first(PAGE), second(PAGE);
  const auto a = At(AddressOf(first));
  const auto b = At(AddressOf(second));
  usm.Allocated(AddressOf(first), first.size(), false);
  usm.Allocated(AddressOf(second), second.size(), false);
  constexpr uint64_t BARRIER = 51, COPY = 52, FENCE = 53;

  // An unsignaled copy before the barrier, which the list holds with the barrier's event.
  auto lists = usm.Resolve({}, {{BARRIER, a}});
  usm.Reserve(lists, FENCE);
  usm.Written(lists, 1, false, false);
  first[0] = 1;
  usm.Waited(BARRIER);
  first[1] = 2;
  Check("the event of a barrier retires an unsignaled copy before it",
        Regions(usm.Capture(a)) == Spans{{1, 1}});

  // A copy with an event of its own before the barrier, which the barrier covers.
  lists = usm.Resolve({}, {{COPY, b}, {BARRIER, a}}, {{BARRIER, {COPY}}});
  usm.Reserve(lists, FENCE);
  usm.Written(lists, 2, false, false);
  first[2] = 3;
  second[0] = 4;
  usm.Waited(BARRIER);
  first[3] = 5;
  second[1] = 6;
  Check("the event of a barrier also retires a copy that has an event of its own",
        Regions(usm.Capture(a)) == Spans{{3, 1}} && Regions(usm.Capture(b)) == Spans{{1, 1}});

  // The barrier covers the copy, and nothing before it wrote.
  lists = usm.Resolve({}, {{COPY, b}}, {{BARRIER, {COPY}}});
  usm.Reserve(lists, FENCE);
  usm.Written(lists, 3, false, false);
  second[2] = 7;
  usm.Waited(BARRIER);
  second[3] = 8;
  Check("a barrier that has no writes of its own retires the events it covers",
        Regions(usm.Capture(b)) == Spans{{3, 1}});

  // A wait for another event does not retire the writes of a barrier.
  lists = usm.Resolve({}, {{BARRIER, a}}, {{BARRIER, {COPY}}});
  usm.Reserve(lists);
  usm.Written(lists, 4, false, false);
  first[4] = 9;
  usm.Waited(COPY);
  first[5] = 10;
  Check("an event the barrier covers does not retire what the barrier signals",
        usm.Capture(a).empty());
}

// Imported memory holds what another API wrote before, which the player keeps.
void TestUsmImportedMemory() {
  UsmMemoryService usm;
  std::vector<uint8_t> fresh(PAGE), imported(PAGE);
  fresh[3] = imported[3] = 7;
  usm.Allocated(AddressOf(fresh), fresh.size(), false);
  usm.Allocated(AddressOf(imported), imported.size(), false, true);
  Check("memory that is not imported is taken for zero, and its bytes are recorded",
        Regions(usm.Capture(At(AddressOf(fresh)))) == Spans{{0, PAGE}});
  Check("imported memory is taken as it is", usm.Capture(At(AddressOf(imported))).empty());
  imported[5] = 9;
  Check("and what the host writes to it then is recorded, the page whole",
        Regions(usm.Capture(At(AddressOf(imported)))) == Spans{{0, PAGE}});
}

// What a regular command list holds of the commands that write memory, by event.
void TestUsmListWrites() {
  constexpr uint64_t COPY = 61, SIGNAL = 62, BARRIER = 63;
  const Reach first = At(0x1000);
  const Reach second = At(0x2000);
  const auto Collect = [](const ListWrites& list) {
    UsmUse use;
    list.AddTo(use.Writes, use.EventWrites, use.EventCovers);
    return use;
  };

  // A copy without an event, then the signal of an event, on a list that runs in order.
  ListWrites ordered;
  ordered.Append(first, 0, true);
  ordered.Append({}, SIGNAL, true);
  auto use = Collect(ordered);
  Check("an event of an in-order list tells that an unsignaled copy before it ended",
        use.Writes.Empty() && use.EventWrites.size() == 1 &&
            use.EventWrites.at(SIGNAL).Addresses == std::vector<uint64_t>{0x1000});

  // The same on a list that does not.
  ListWrites unordered;
  unordered.Append(first, 0, false);
  unordered.Append({}, SIGNAL, false);
  use = Collect(unordered);
  Check("an event of another list tells nothing about the commands before it",
        use.Writes.Addresses == std::vector<uint64_t>{0x1000} && use.EventWrites.empty() &&
            use.EventCovers.empty());

  // A copy with an event of its own, then another command with one, on a list in order.
  ListWrites events;
  events.Append(first, COPY, true);
  events.Append(second, SIGNAL, true);
  use = Collect(events);
  Check("a later event of an in-order list covers the earlier one",
        use.EventWrites.size() == 2 && use.EventCovers[SIGNAL] == std::vector<uint64_t>{COPY} &&
            !use.EventCovers.contains(COPY));

  // A barrier covers what is before it on any list, and not what is after.
  ListWrites barrier;
  barrier.Append(first, COPY, false);
  barrier.Append(second, 0, false);
  barrier.Barrier(BARRIER);
  barrier.Append(first, 0, false);
  use = Collect(barrier);
  Check("a barrier covers the events and the writes before it, and not those after",
        use.EventCovers[BARRIER] == std::vector<uint64_t>{COPY} &&
            use.EventWrites.at(BARRIER).Addresses == std::vector<uint64_t>{0x2000} &&
            use.Writes.Addresses == std::vector<uint64_t>{0x1000});

  // A barrier covers the events another barrier covered.
  barrier.Barrier(SIGNAL);
  use = Collect(barrier);
  Check("a later barrier covers the events of an earlier one too",
        use.EventCovers[SIGNAL] == std::vector<uint64_t>({COPY, BARRIER}));
  barrier.Barrier(0);
  Check("a barrier without an event changes nothing",
        Collect(barrier).EventCovers == use.EventCovers);
}

void TestUsmSynchronousAfterAsync() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(PAGE);
  const auto reach = At(AddressOf(memory));
  usm.Allocated(AddressOf(memory), memory.size(), false);
  usm.Written(reach, 1, false, false);
  auto sync = usm.Resolve(reach);
  usm.Reserve(sync);
  driver.Ended[1000] = true;
  memory[0] = 1;
  usm.Written(sync, 2, false, true);
  memory[1] = 2;
  Check("a synchronous return retires earlier completed markers before the next host write",
        driver.Released.contains(1000) && Regions(usm.Capture(reach)) == Spans{{1, 1}});
  usm.Written(reach, 1, false, false);
  usm.Written(reach, 2, false, true);
  memory[2] = 3;
  Check("unrelated unfinished work still protects the allocation",
        usm.Capture(reach).empty() && !driver.Released.contains(1001));
  driver.Ended[1001] = true;
  usm.Waited();
  memory[3] = 4;
  Check("the last writer establishes the baseline", Regions(usm.Capture(reach)) == Spans{{3, 1}});

  usm.Written(reach, 1, false, false);
  auto callbacks = driver.Get();
  callbacks.Ended = [&](Marker) {
    Free(usm, AddressOf(memory));
    usm.Allocated(AddressOf(memory), memory.size(), false);
    return true;
  };
  usm.SetDriver(std::move(callbacks));
  usm.Written(reach, 2, false, true);
  Check("a replacement allocated during the poll does not inherit the old writer's baseline",
        driver.Released.contains(1002) && Regions(usm.Capture(reach)) == Spans{{0, PAGE}});
}

void TestUsmMemoryTheDriverProtects() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(2 * PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), true);
  usm.SetKernelArg(5, 0, address);
  const auto kernel = [&] { return usm.KernelReach(5); };

  memory[0] = 1;
  Check("what the host wrote before the driver protected the memory is recorded",
        usm.Capture(kernel()).size() == 1);
  usm.Written(kernel(), 1, true, false);
  driver.Protected.insert(address);
  memory[PAGE] = 2;
  driver.Ended[1000] = true;
  usm.Waited();
  Check("protected memory is not captured", usm.Capture(kernel()).empty());
  Check("a fault in protected memory hashes nothing", !usm.Faulted(address + 10));

  driver.Protected.erase(address);
  Check("a fault in memory the driver moved back hashes it", usm.Faulted(address + 10));
  Check("a fault elsewhere hashes nothing", !usm.Faulted(address + memory.size()));
  memory[1] = 3;
  Check("what the device wrote before the fault is not recorded, what the host wrote is",
        Regions(usm.Capture(kernel())) == Spans{{1, 1}} && driver.DeviceReads == 0);
}

// Any command may move shared memory to a device, also memory the host wrote after the last
// capture point that read it.
void TestUsmMemoryMovedBeforeItWasCaptured() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(2 * PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), true);

  memory[5] = 1;
  driver.Protected.insert(address);
  Check("what the host wrote before the memory was moved is read through the device",
        Regions(usm.Capture(At(address))) == Spans{{0, PAGE}} && driver.DeviceReads == 1);
  Check("which seals the memory", usm.Capture(At(address)).empty() && driver.DeviceReads == 1);

  driver.Protected.erase(address);
  Check("a fault in memory no device wrote hashes nothing", !usm.Faulted(address + 5));
  memory[PAGE + 6] = 2;
  driver.Protected.insert(address);
  Check("and unseals it, as the host may write it before it is moved again",
        Regions(usm.Capture(At(address))) == Spans{{PAGE, PAGE}} && driver.DeviceReads == 2);

  driver.Protected.erase(address);
  usm.Faulted(address);
  driver.Protected.insert(address);
  driver.FailDeviceReads = true;
  usm.Capture(At(address));
  const auto failure = usm.Failure();
  Check("a read through the device that failed is a failure",
        failure && failure->find("through the device") != std::string::npos);
}

void TestUsmReservedMemory() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), true);
  auto captured = usm.Resolve(At(address));
  usm.Reserve(captured);
  memory[0] = 1;
  Check("other capture points leave reserved memory as it is", usm.Capture(At(address)).empty());
  usm.Unreserve(captured);
  Check("until the call that was to give the commands failed",
        Regions(usm.Capture(At(address))) == Spans{{0, PAGE}});

  usm.Reserve(captured);
  usm.Written(captured, 1, true, false);
  memory[1] = 2;
  Check("Written turns the reservation into a pending command",
        usm.Capture(At(address)).empty() && driver.Timelines.size() == 1);
  driver.Ended[1000] = true;
  usm.Waited();
  memory[2] = 3;
  Check("which is no reservation once it ended",
        Regions(usm.Capture(At(address))) == Spans{{2, 1}});

  Reach indirect;
  indirect.IndirectShared = true;
  auto maybe = usm.Resolve(indirect);
  usm.Reserve(maybe);
  memory[3] = 4;
  Check("memory the commands may use through indirect access is reserved as well",
        usm.Capture(At(address)).empty());
  usm.Written(maybe, 2, true, false);
  memory[4] = 5;
  Check("and pending after the call", usm.Capture(At(address)).empty());
  driver.Ended[driver.NextMarker - 1] = true;
  usm.Waited();
  memory[5] = 6;
  Check("until it ended, so what changed meanwhile is taken for what the commands wrote",
        Regions(usm.Capture(At(address))) == Spans{{5, 1}} && driver.DeviceReads == 0);
}

// Another thread may free resident memory a capture point reaches.
void TestUsmMemoryBeingFreed() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), true);
  const uint64_t id = usm.Freeing(address);
  memory[0] = 1;
  Check("capture points leave memory being freed as it is",
        id != 0 && usm.Capture(At(address)).empty());
  usm.NotFreed(address, id);
  Check("and read it again once the free failed",
        Regions(usm.Capture(At(address))) == Spans{{0, PAGE}});
  usm.Freed(address, usm.Freeing(address));
  Check("a free forgets it", !usm.HasAllocations() && usm.Freeing(address) == 0);
}

// A kernel writes a field of a page, and the host another field of it after a sync point.
void TestUsmHostWrites() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(2 * PAGE + 20);
  usm.Allocated(AddressOf(memory), memory.size(), false);
  usm.SetKernelArg(5, 0, AddressOf(memory));
  const auto kernel = [&] { return usm.KernelReach(5); };
  memory[3] = 1;
  Check("memory no device wrote is recorded by pages",
        Regions(usm.Capture(kernel())) == Spans{{0, PAGE}});

  usm.Written(kernel(), 1, true, false);
  std::fill_n(&memory[100], 8, uint8_t{0xAA});
  driver.Ended[1000] = true;
  usm.Waited();
  memory[200] = 2;
  memory[2 * PAGE + 18] = 3;
  const auto updates = usm.Capture(kernel());
  Check("after a sync point only the bytes the host wrote are recorded",
        Regions(updates) == Spans{{200, 1}, {2 * PAGE + 18, 1}} &&
            RegionByte(updates[0], 0, 0) == 2 && RegionByte(updates[0], 1, 0) == 3);
  memory[208] = 4;
  memory[209] = 4;
  memory[223] = 4;
  memory[300] = 5;
  Check("bytes that touch are merged, bytes apart are not",
        Regions(usm.Capture(kernel())) == Spans{{208, 2}, {223, 1}, {300, 1}});

  usm.Written(kernel(), 1, true, false);
  memory[600] = 0xCC;
  driver.Ended[1001] = true;
  Check("a command found ended at a capture point is copied", usm.Capture(kernel()).empty());
  memory[700] = 7;
  Check("and the host's write after it is recorded alone",
        Regions(usm.Capture(kernel())) == Spans{{700, 1}} && !usm.Failure());
}

// Two 32-bit fields share an 8-byte word: a kernel writes one and the host the other. A word
// that holds an address, before or after, is recorded whole, as the player translates it.
void TestUsmChangedBytes() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(PAGE);
  usm.Allocated(AddressOf(memory), memory.size(), false);
  usm.SetKernelArg(5, 0, AddressOf(memory));
  const auto kernel = [&] { return usm.KernelReach(5); };
  usm.Written(kernel(), 1, true, false);
  std::fill_n(&memory[804], 4, uint8_t{0x11});
  driver.Ended[1000] = true;
  usm.Waited();
  memory[800] = 9;
  const auto field = usm.Capture(kernel());
  Check("the host's field is recorded without the device's in the same word",
        Regions(field) == Spans{{800, 1}} && RegionByte(field[0], 0, 0) == 9);

  const uint64_t address = 0x0000'7FF0'1234'5600;
  driver.Addresses.insert(address);
  std::memcpy(&memory[808], &address, sizeof(address));
  Check("a word that holds an address is recorded whole",
        Regions(usm.Capture(kernel())) == Spans{{808, 8}});
  const uint64_t value = address + 0x10;
  std::memcpy(&memory[808], &value, sizeof(value));
  Check("a word that held an address is recorded whole",
        Regions(usm.Capture(kernel())) == Spans{{808, 8}});
  memory[817] = 1;
  Check("other words by the bytes that changed", Regions(usm.Capture(kernel())) == Spans{{817, 1}});
}

// Memory that starts a byte after an 8-byte boundary, as host memory the application did not
// allocate through Level Zero may: the words that hold addresses are aligned in the address
// space, and one of them is across two pages.
void TestUsmUnalignedWords() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(2 * PAGE + 8);
  const size_t skew = (9 - AddressOf(memory) % 8) % 8;
  const uint64_t start = AddressOf(memory, skew);
  uint8_t* bytes = memory.data() + skew;
  usm.Allocated(start, 2 * PAGE, false);
  usm.SetKernelArg(5, 0, start);
  const auto kernel = [&] { return usm.KernelReach(5); };
  const uint64_t address = 0x0000'7FF0'1234'5600;
  driver.Addresses.insert(address);
  // The first byte of the address is zero, so only the second page changes.
  std::memcpy(bytes + PAGE - 1, &address, sizeof(address));
  Check("a changed page is recorded with the words it shares with the page before",
        Regions(usm.Capture(kernel())) == Spans{{PAGE - 1, PAGE + 1}});

  usm.Written(kernel(), 1, true, false);
  driver.Ended[1000] = true;
  usm.Waited();
  const uint64_t moved = address + 0x10;
  std::memcpy(bytes + PAGE - 1, &moved, sizeof(moved));
  Check("an address across pages of which one page changed is recorded whole",
        Regions(usm.Capture(kernel())) == Spans{{PAGE - 1, 8}});
  const uint64_t other = 0x0000'7FF2'ABCD'EF11;
  driver.Addresses.insert(other);
  std::memcpy(bytes + PAGE - 1, &other, sizeof(other));
  Check("an address across pages that both changed is recorded whole once",
        Regions(usm.Capture(kernel())) == Spans{{PAGE - 1, 8}});
  bytes[PAGE + 20] = 1;
  Check("the copy holds what was recorded",
        Regions(usm.Capture(kernel())) == Spans{{PAGE + 20, 1}});
}

// A table holds addresses of other memory, which is freed and allocated again at the same place.
void TestUsmReusedAddresses(bool copied) {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> table(2 * PAGE);
  usm.Allocated(AddressOf(table), table.size(), false);
  usm.SetKernelArg(5, 0, AddressOf(table));
  const auto kernel = [&] { return usm.KernelReach(5); };
  if (copied) {
    usm.Written(kernel(), 1, true, false);
    driver.Ended[1000] = true;
    usm.Waited();
  }
  const uint64_t device = 0x0000'7FF0'0000'0000;
  const uint64_t other = 0x0000'7FF1'0000'0000;
  usm.Placed(device, PAGE);
  usm.Placed(other, PAGE);
  driver.Addresses.insert({device + 0x40, other});
  const uint64_t inDevice = device + 0x40;
  std::memcpy(&table[24], &other, sizeof(other));
  std::memcpy(&table[PAGE + 16], &inDevice, sizeof(inDevice));
  usm.Capture(kernel());

  usm.Placed(device, 2 * PAGE);
  const Spans expected = copied ? Spans{{PAGE + 16, sizeof(uint64_t)}} : Spans{{PAGE, PAGE}};
  Check(copied ? "an unchanged word that holds an address of memory allocated again is recorded"
               : "an unchanged page that holds an address of memory allocated again is recorded",
        Regions(usm.Capture(kernel())) == expected);
  Check("once", usm.Capture(kernel()).empty());
  usm.Placed(0x0000'7FF2'0000'0000, PAGE);
  usm.Placed(other + PAGE, PAGE);
  Check("memory allocated where none was is not allocated again", usm.Capture(kernel()).empty());
}

void TestUsmCopiesFailClearly() {
  FakeUsmDriver driver;
  UsmDriver usmDriver = driver.Get();
  UsmMemoryService* service = nullptr;
  uint64_t faultAt = 0;
  bool isProtected = false;
  // An access faults on another thread while the service holds its lock.
  usmDriver.Readable = [&](uint64_t, size_t) {
    if (faultAt != 0) {
      std::thread([&] { service->Faulted(std::exchange(faultAt, 0)); }).join();
    }
    return !isProtected;
  };
  UsmMemoryService usm(usmDriver);
  service = &usm;
  usm.SetCopyLimit(PAGE);
  std::vector<uint8_t> memory(2 * PAGE);
  usm.Allocated(AddressOf(memory), memory.size(), true);
  usm.SetKernelArg(5, 0, AddressOf(memory));
  usm.Written(usm.KernelReach(5), 1, true, false);
  driver.Ended[1000] = true;
  usm.Waited();
  const auto failure = usm.Failure();
  Check("copies beyond the limit are a failure that asks for more memory",
        failure && failure->find("more memory") != std::string::npos);

  UsmMemoryService faulted(usmDriver);
  service = &faulted;
  faulted.Allocated(AddressOf(memory), memory.size(), true);
  // A command that may write the memory ended while the driver protected it.
  const auto deviceWrote = [&] {
    faulted.Written(At(AddressOf(memory)), 1, true, false);
    driver.Ended[driver.NextMarker - 1] = true;
    isProtected = true;
    faulted.Waited();
  };
  deviceWrote();
  isProtected = false;
  Check("a fault copies shared memory a device may have written",
        faulted.Faulted(AddressOf(memory, 8)));
  memory[1] = 1;
  Check("the host's write after the fault is recorded alone",
        Regions(faulted.Capture(At(AddressOf(memory)))) == Spans{{1, 1}});
  for (const size_t at : {PAGE + 8, PAGE + 64}) {
    deviceWrote();
    isProtected = false;
    memory[at - 8] = 2;
    Check("later faults copy again, the last into the copy the one before replaced",
          faulted.Faulted(AddressOf(memory, 8)));
    memory[at] = 3;
    Check("and the host's write after each is recorded alone",
          Regions(faulted.Capture(At(AddressOf(memory)))) == Spans{{at, 1}});
  }
  faultAt = AddressOf(memory, 8);
  faulted.Capture(At(AddressOf(memory)));
  Check("a fault the service had no lock for in memory no device wrote is no failure",
        !faulted.Failure().has_value());
  deviceWrote();
  faultAt = AddressOf(memory, 8);
  faulted.Capture(At(AddressOf(memory)));
  Check("one in memory a device may have written is a failure", faulted.Failure().has_value());
}

// A fault the service had no lock for once it read the memory keeps nothing it read, and the
// recording stops.
void TestUsmFaultReadWithoutTheLock() {
  constexpr size_t SIZE = 16 << 20;
  FakeUsmDriver driver;
  UsmDriver usmDriver = driver.Get();
  UsmMemoryService* service = nullptr;
  std::vector<uint8_t> memory(SIZE);
  bool hold = false;
  std::promise<void> started;
  std::promise<void> finished;
  auto release = finished.get_future();
  const auto faultThread = std::this_thread::get_id();
  std::thread holder;
  bool isProtected = false;
  usmDriver.Readable = [&](uint64_t, size_t) {
    if (std::exchange(hold, false)) {
      // Start the contender before the fault releases the lock to read the memory.
      // Keep the lock until the fault has tried to reacquire it, even on a slow machine.
      holder = std::thread([&] {
        started.set_value();
        service->Capture(At(AddressOf(memory)));
      });
      started.get_future().wait();
    } else if (std::this_thread::get_id() != faultThread) {
      release.wait();
    }
    return !isProtected;
  };
  UsmMemoryService usm(usmDriver);
  service = &usm;
  usm.SetCopyLimit(2 * SIZE);
  usm.Allocated(AddressOf(memory), SIZE, true);
  usm.Written(At(AddressOf(memory)), 1, true, false);
  driver.Ended[1000] = true;
  isProtected = true;
  usm.Waited();
  isProtected = false;
  hold = true;
  const bool kept = usm.Faulted(AddressOf(memory));
  finished.set_value();
  holder.join();
  Check("a fault the service had no lock for after the read keeps no hashes", !kept);
  const auto failure = usm.Failure();
  Check("and is a failure", failure && failure->find("busy") != std::string::npos);
}

#ifdef _WIN32
// Memory that faults at the first access, as memory a driver protects does. The handler of the
// fault calls g_OnFault and makes the memory readable.
uint8_t* g_FaultingMemory = nullptr;
size_t g_FaultingSize = 0;
std::function<void()> g_OnFault;

LONG CALLBACK FaultingMemoryHandler(EXCEPTION_POINTERS* exception) {
  const EXCEPTION_RECORD* record = exception->ExceptionRecord;
  const auto start = reinterpret_cast<ULONG_PTR>(g_FaultingMemory);
  if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record->NumberParameters < 2 ||
      record->ExceptionInformation[1] - start >= g_FaultingSize) {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  if (g_OnFault) {
    g_OnFault();
  }
  DWORD protection = 0;
  VirtualProtect(g_FaultingMemory, g_FaultingSize, PAGE_READWRITE, &protection);
  return EXCEPTION_CONTINUE_EXECUTION;
}

// A read of memory may fault into the handler of a driver, which may wait for a thread that
// waits for the lock of the service.
void TestUsmReadsWithoutTheLock() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  g_FaultingSize = 2 * PAGE;
  g_FaultingMemory = static_cast<uint8_t*>(
      VirtualAlloc(nullptr, g_FaultingSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  const uint64_t address = reinterpret_cast<uintptr_t>(g_FaultingMemory);
  usm.Allocated(address, g_FaultingSize, true);
  usm.SetKernelArg(5, 0, address);
  size_t faults = 0;
  size_t locked = 0;
  g_OnFault = [&] {
    ++faults;
    auto probe = std::async(std::launch::async, [&usm, address] { usm.Contains(address); });
    if (probe.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
      ++locked;
    }
  };
  void* handler = AddVectoredExceptionHandler(1, FaultingMemoryHandler);
  const auto protect = [] {
    DWORD protection = 0;
    VirtualProtect(g_FaultingMemory, g_FaultingSize, PAGE_NOACCESS, &protection);
  };

  usm.Written(usm.KernelReach(5), 1, true, false);
  g_FaultingMemory[10] = 1;
  driver.Ended[1000] = true;
  protect();
  usm.Waited();
  g_FaultingMemory[20] = 2;
  protect();
  const auto updates = usm.Capture(usm.KernelReach(5));
  RemoveVectoredExceptionHandler(handler);
  g_OnFault = nullptr;
  Check("the service reads memory without its lock at sync and capture points",
        faults == 2 && locked == 0);
  Check("and keeps what it read", Regions(updates) == Spans{{20, 1}});
  Free(usm, address);
  VirtualFree(g_FaultingMemory, 0, MEM_RELEASE);
}

void TestUsmSharedAccess() {
  const auto allowed = [](ze_device_handle_t device,
                          ze_pfnDeviceGetMemoryAccessProperties_t query) {
    try {
      CheckUsmSharedAccess(device, query);
      return true;
    } catch (const std::runtime_error&) {
      return false;
    }
  };
  ze_memory_access_cap_flags_t caps = ZE_MEMORY_ACCESS_CAP_FLAG_RW;
  const auto device = reinterpret_cast<ze_device_handle_t>(&caps);
  const auto query = [](ze_device_handle_t handle, ze_device_memory_access_properties_t* props) {
    if (handle != nullptr) {
      props->sharedSingleDeviceAllocCapabilities =
          *reinterpret_cast<ze_memory_access_cap_flags_t*>(handle);
    }
    return ZE_RESULT_SUCCESS;
  };
  Check("shared memory requires a known device", !allowed(nullptr, query));
  Check("shared memory requires a successful query",
        !allowed(device, [](ze_device_handle_t, ze_device_memory_access_properties_t*) {
          return ZE_RESULT_ERROR_DEVICE_LOST;
        }));
  Check("non-concurrent shared memory is supported", allowed(device, query));
  caps |= ZE_MEMORY_ACCESS_CAP_FLAG_CONCURRENT;
  Check("concurrent shared memory is refused", !allowed(device, query));
  caps = ZE_MEMORY_ACCESS_CAP_FLAG_CONCURRENT_ATOMIC;
  Check("concurrent atomic access is refused", !allowed(device, query));
}

constexpr DWORD WRAPPER_EXCEPTION = 0xE0424242;

template <typename State, typename Callable>
bool CatchWrapperException(State& state, Callable& call) {
  __try {
    InvokeSkippingKeysOnException("test", call, state);
  } __except (GetExceptionCode() == WRAPPER_EXCEPTION ? EXCEPTION_EXECUTE_HANDLER
                                                      : EXCEPTION_CONTINUE_SEARCH) {
    return true;
  }
  return false;
}

void TestUsmWrapperException() {
  auto& usm = UsmMemoryService::Get();
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), false);
  const auto reach = At(address);
  constexpr uint64_t EVENT = 123;
  UsmCaptured submission;
  auto submit = [&](UsmCaptured& state) {
    auto captured = usm.Resolve(reach);
    usm.Reserve(captured, EVENT);
    state = UsmCaptured(std::move(captured));
    RaiseException(WRAPPER_EXCEPTION, 0, 0, nullptr);
    return ZE_RESULT_SUCCESS;
  };
  Check("an interrupted submission drops its reservation",
        CatchWrapperException(submission, submit) && submission.Empty());
  usm.Waited(EVENT);
  memory[0] = 1;
  Check("host writes after the interrupted call are captured", usm.Capture(reach).size() == 1);

  UsmAllocation allocation;
  auto free = [&](UsmAllocation& state) {
    state = UsmAllocation(address, usm.Freeing(address), 1);
    RaiseException(WRAPPER_EXCEPTION, 0, 0, nullptr);
    return ZE_RESULT_SUCCESS;
  };
  Check("an interrupted free reaches the application", CatchWrapperException(allocation, free));
  memory[1] = 2;
  Check("an interrupted free makes the allocation readable again", usm.Capture(reach).size() == 1);
  Free(usm, address);
}

// A read from the host while a device uses the memory makes the driver move the memory back.
void TestUsmReserveWaitsForReads() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  g_FaultingSize = PAGE;
  g_FaultingMemory = static_cast<uint8_t*>(
      VirtualAlloc(nullptr, g_FaultingSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  const uint64_t address = reinterpret_cast<uintptr_t>(g_FaultingMemory);
  usm.Allocated(address, g_FaultingSize, true);
  g_FaultingMemory[0] = 1;
  auto captured = usm.Resolve(At(address));
  std::future<void> reserve;
  bool waited = false;
  g_OnFault = [&] {
    reserve = std::async(std::launch::async, [&usm, &captured] { usm.Reserve(captured); });
    waited = reserve.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout;
  };
  void* handler = AddVectoredExceptionHandler(1, FaultingMemoryHandler);
  DWORD protection = 0;
  VirtualProtect(g_FaultingMemory, g_FaultingSize, PAGE_NOACCESS, &protection);
  const auto updates = usm.Capture(At(address));
  RemoveVectoredExceptionHandler(handler);
  g_OnFault = nullptr;
  Check("a reservation waits for a read from the host another thread started",
        waited && reserve.valid() &&
            reserve.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
  Check("which keeps nothing once the memory is reserved", updates.empty());
  usm.Unreserve(captured);
  Free(usm, address);
  VirtualFree(g_FaultingMemory, 0, MEM_RELEASE);
}

// A read of memory that faults, as one of memory the application freed meanwhile does, ends
// the read of the allocation and fails the recording.
void TestUsmReadFaults() {
  FakeUsmDriver driver;
  UsmDriver usmDriver = driver.Get();
  usmDriver.Readable = [](uint64_t, size_t) { return false; };
  usmDriver.ReadThroughDevice = [](uint64_t, uint8_t*, size_t) {
    RaiseException(EXCEPTION_ACCESS_VIOLATION, 0, 0, nullptr);
    return true;
  };
  UsmMemoryService usm(usmDriver);
  std::vector<uint8_t> memory(PAGE);
  const auto reach = At(AddressOf(memory));
  usm.Allocated(AddressOf(memory), memory.size(), true);
  const auto updates = usm.Capture(reach);
  const auto failure = usm.Failure();
  Check("a read that faults keeps nothing and fails the recording",
        updates.empty() && failure && failure->find("could not read") != std::string::npos);
  auto captured = usm.Resolve(reach);
  auto reserve = std::async(std::launch::async, [&] { usm.Reserve(captured); });
  Check("and leaves no read of the allocation behind",
        reserve.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
  reserve.wait();
  usm.Unreserve(captured);
}

void TestUsmParallelReadFaults() {
  // Memory this large is hashed on the threads of a pool, where only a guard of each thread
  // catches a fault.
  constexpr size_t SIZE = 16 * PAGE * 1024;
  auto* memory =
      static_cast<uint8_t*>(VirtualAlloc(nullptr, SIZE, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE));
  Check("parallel read faults: the test memory", memory != nullptr);
  if (memory == nullptr) {
    return;
  }
  const uint64_t address = reinterpret_cast<uintptr_t>(memory);
  UsmMemoryService usm;
  usm.Allocated(address, SIZE, false);
  // The application frees most of the memory while the recorder reads it.
  VirtualFree(memory + SIZE / 4, SIZE / 2, MEM_DECOMMIT);
  const auto updates = usm.Capture(At(address));
  const auto failure = usm.Failure();
  Check("parallel read faults: a fault on a pool thread fails the recording",
        updates.empty() && failure && failure->find("could not read") != std::string::npos);
  VirtualFree(memory, 0, MEM_RELEASE);
}
#endif

void TestUsmReachOfKernels() {
  UsmMemoryService usm;
  std::vector<uint8_t> host(64);
  std::vector<uint8_t> shared(64);
  usm.Allocated(AddressOf(host), host.size(), false);
  usm.Allocated(AddressOf(shared), shared.size(), true);
  const auto touch = [&] {
    ++host[0];
    ++shared[0];
  };
  const auto addresses = [](const std::vector<UsmMemoryService::Update>& updates) {
    std::vector<uint64_t> result;
    for (const auto& update : updates) {
      result.push_back(update.Address);
    }
    std::sort(result.begin(), result.end());
    return result;
  };
  const auto sorted = [](std::vector<uint64_t> values) {
    std::sort(values.begin(), values.end());
    return values;
  };
  const auto capture = [&](uint64_t kernel) { return usm.Capture(usm.KernelReach(kernel)); };

  touch();
  Check("a kernel without arguments reaches nothing", usm.KernelReach(7).Empty());
  usm.SetIndirectAccess(7, false, true);
  Check("indirect shared access reaches every shared allocation",
        addresses(capture(7)) == std::vector<uint64_t>{AddressOf(shared)});
  usm.SetIndirectAccess(7, true, false);
  touch();
  Check("indirect host access reaches every host allocation",
        addresses(capture(7)) == std::vector<uint64_t>{AddressOf(host)});

  usm.SetIndirectAccess(7, false, false);
  usm.SetKernelArg(7, 2, AddressOf(shared, 63));
  usm.SetKernelArg(7, 3, 0x1234);
  touch();
  Check("an argument that points into an allocation reaches it, another value nothing",
        addresses(capture(7)) == std::vector<uint64_t>{AddressOf(shared)});
  usm.SetKernelArg(7, 3, AddressOf(host));
  touch();
  Check("each argument reaches its allocation",
        addresses(capture(7)) == sorted({AddressOf(host), AddressOf(shared)}));
  usm.ClearKernelArg(7, 2);
  usm.SetKernelArg(7, 3, AddressOf(host, 64));
  Check("a cleared argument and the end of an allocation reach nothing",
        usm.KernelReach(7).Addresses.empty());
  usm.SetKernelArg(7, 3, AddressOf(host));
  usm.RemoveKernel(7);
  Check("a removed kernel reaches nothing", usm.KernelReach(7).Empty());
}

void TestUsmResidentMemory() {
  UsmMemoryService usm;
  std::vector<uint8_t> shared(64);
  std::vector<uint8_t> host(64);
  std::vector<uint8_t> later(64);
  usm.Allocated(AddressOf(shared), shared.size(), true);
  usm.Allocated(AddressOf(host), host.size(), false);
  Reach resident;
  resident.Resident = true;
  const auto capture = [&] {
    ++shared[0];
    ++host[0];
    ++later[0];
    std::vector<uint64_t> result;
    for (const auto& update : usm.Capture(resident)) {
      result.push_back(update.Address);
    }
    std::sort(result.begin(), result.end());
    return result;
  };
  const auto sorted = [](std::vector<uint64_t> values) {
    std::sort(values.begin(), values.end());
    return values;
  };

  Check("no memory is resident at first", capture().empty());
  usm.MadeResident(AddressOf(shared, 16), 8);
  Check("an allocation with bytes made resident is reached",
        capture() == std::vector<uint64_t>{AddressOf(shared)});
  usm.MadeResident(AddressOf(host), host.size());
  usm.Evicted(AddressOf(shared, 16), 4);
  Check("until all its resident bytes are evicted",
        capture() == sorted({AddressOf(shared), AddressOf(host)}));
  usm.Evicted(AddressOf(shared, 20), 4);
  Check("then it is not", capture() == std::vector<uint64_t>{AddressOf(host)});

  usm.Freed(AddressOf(host), usm.AllocationAt(AddressOf(host)));
  usm.Allocated(AddressOf(host), host.size(), false);
  Check("memory allocated where resident memory was freed is not resident", capture().empty());
  usm.MadeResident(AddressOf(later), later.size());
  usm.Allocated(AddressOf(later), later.size(), true);
  Check("bytes made resident before the service kept them do not count", capture().empty());
}

void TestUsmWrittenMemoryIsWhatWasCaptured() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> first(64);
  std::vector<uint8_t> second(64);
  std::vector<uint8_t> third(64);
  usm.Allocated(AddressOf(first), first.size(), true);
  usm.Allocated(AddressOf(second), second.size(), true);
  usm.Allocated(AddressOf(third), third.size(), true);
  Reach kernel = At(AddressOf(first));
  kernel.Resident = true;
  usm.MadeResident(AddressOf(third), third.size());

  auto captured = usm.Resolve(kernel);
  ++first[0];
  Check("the capture point records the memory the kernel reaches",
        usm.Capture(kernel).size() == 1 && captured.Allocations.size() == 2);
  ++second[0];
  usm.MadeResident(AddressOf(second), second.size());
  usm.Reserve(captured);
  usm.Written(captured, 1, true, false);
  Check("memory made resident after the capture point is not pending",
        Regions(usm.Capture(At(AddressOf(second)))) == Spans{{0, second.size()}});
  ++first[1];
  Check("memory the commands were given is pending", usm.Capture(At(AddressOf(first))).empty());
  ++third[0];
  Check("memory they reach only through residency is pending as well",
        usm.Capture(At(AddressOf(third))).empty());
  ++third[1];
  driver.Ended[1000] = true;
  usm.Waited();
  Check("and a sync point takes what changed in it for what the commands wrote",
        usm.Capture(At(AddressOf(third))).empty());
  Reach indirect;
  indirect.IndirectShared = true;
  Check("commands that reach memory only through indirect access take a marker",
        usm.Written(indirect, 2, true, false) && driver.NextMarker == 1002);

  auto freed = usm.Resolve(At(AddressOf(second)));
  usm.Reserve(freed);
  Free(usm, AddressOf(second));
  usm.Allocated(AddressOf(second), second.size(), true);
  Check("an allocation freed since the capture point is left out",
        usm.Written(freed, 1, true, false) && driver.NextMarker == 1002);
}

Reach Range(uint64_t address, size_t size) {
  Reach reach;
  reach.Ranges.emplace_back(address, address + size);
  return reach;
}

#ifdef _WIN32
void TestGraphPlainMemory() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  UsmGraphMemory graphs;
  std::vector<uint8_t> source(64), destination(64), other(64);
  for (const auto* buffer : {&source, &destination, &other}) {
    usm.PlainUsed(AddressOf(*buffer), buffer->size());
  }
  const auto graph = reinterpret_cast<ze_graph_handle_t>(uintptr_t{1});
  const auto parent = reinterpret_cast<ze_graph_handle_t>(uintptr_t{2});
  UsmUse copy;
  copy.Reads = Range(AddressOf(source), source.size());
  copy.Writes = Range(AddressOf(destination), destination.size());
  graphs.Append(graph, copy);
  graphs.End(graph, 10);
  graphs.Instantiate(10, 11);
  graphs.Instantiate(10, 12);
  graphs.Append(parent, graphs.Use(11));
  graphs.End(parent, 20);
  graphs.Instantiate(20, 21);
  graphs.Destroy(11);
  graphs.Destroy(10);

  source[0] = 7;
  const auto first = graphs.Use(12);
  const auto updates = usm.Capture(first.Reads);
  Check("graph: the first execution reads the current source only",
        updates.size() == 1 && updates[0].Address == AddressOf(source) &&
            updates[0].Data == source);
  Check("graph: only the destination is a plain writer",
        first.Writes.Ranges == copy.Writes.Ranges && first.Writes.IndirectHost &&
            first.Writes.IndirectShared && usm.Written(first.Writes, 1, true, false));
  destination[0] = 7;
  driver.Ended[1000] = true;
  usm.Waited();
  source[0] = 9;
  const auto second = usm.Capture(graphs.Use(12).Reads);
  Check("graph: a later execution captures new host bytes",
        second.size() == 1 && second[0].Data == source);
  Check("graph: nested graphs keep both ranges and do not record device writes",
        graphs.Use(21).Reads.Ranges == copy.Reads.Ranges &&
            graphs.Use(21).Writes.Ranges == copy.Writes.Ranges &&
            usm.Capture(graphs.Use(21).Writes).empty());

  UsmUse lists;
  lists.EventWrites[5] = Range(AddressOf(other), other.size());
  graphs.Append(graph, lists);
  graphs.End(graph, 30);
  graphs.Instantiate(30, 31);
  graphs.Destroy(12);
  Check("graph: a reused handle keeps only its own list's event writes",
        graphs.Use(31).Reads.Empty() &&
            graphs.Use(31).Writes.Ranges == lists.EventWrites[5].Ranges &&
            graphs.Use(12).Reads.Empty());
}
#endif

// Host memory of malloc that copies read and write, used by ranges that grow.
void TestPlainHostMemory() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(3 * PAGE);
  const uint64_t address = AddressOf(memory);
  const uint64_t used = address + 100;
  usm.PlainUsed(used, 2 * PAGE);
  const auto first = usm.Capture(Range(used, 2 * PAGE));
  Check("the first capture point records the bytes a command uses whole, also zero pages",
        Regions(first) == Spans{{0, 2 * PAGE}} && first[0].Address == used);
  Check("and the next one what changed", usm.Capture(Range(used, 2 * PAGE)).empty());
  memory[105] = 1;
  Check("pages no device wrote are recorded whole, with the word they share with the next page",
        Regions(usm.Capture(Range(used, 2 * PAGE))) == Spans{{0, PAGE + 4}});

  usm.PlainUsed(address, memory.size());
  const auto grown = usm.Capture(Range(address, memory.size()));
  Check("bytes a later command uses that no fragment holds become fragments of their own",
        grown.size() == 2 && grown[0].Address == address && grown[1].Address == used + 2 * PAGE &&
            grown[0].Regions[0].Size == 100 && grown[1].Regions[0].Size == PAGE - 100);

  Check("a copy that writes the memory gets a marker",
        usm.Written(Range(address + 200, 8), 1, true, false) && driver.Timelines[1000] == 1);
  memory[200] = 7;
  Check("memory a running copy may write is not captured",
        usm.Capture(Range(address, memory.size())).empty());
  driver.Ended[1000] = true;
  usm.Waited();
  memory[300] = 8;
  Check("after a sync point only the bytes the host wrote are recorded",
        Regions(usm.Capture(Range(address, memory.size()))) == Spans{{200, 1}});

  usm.SetKernelArg(5, 0, used);
  usm.SetIndirectAccess(5, true, true);
  memory[400] = 9;
  Check("kernels reach no fragment",
        usm.KernelReach(5).Addresses.empty() && usm.Capture(usm.KernelReach(5)).empty());
  Check("a fault in a fragment hashes nothing", !usm.Faulted(used));

  // The memory was freed and its first bytes are no longer readable.
  driver.Protected.insert(used);
  usm.PlainUsed(used, 16);
  Check("a fragment that cannot be read wholly is replaced by the bytes a command uses",
        usm.Contains(used) && !usm.Contains(used + 16) && usm.Contains(address));
  usm.Capture(Range(used, 16));
  const auto failure = usm.Failure();
  Check("memory a command uses that cannot be read is a failure",
        failure && failure->find("cannot read") != std::string::npos);

  UsmMemoryService allocated(driver.Get());
  allocated.PlainUsed(address, memory.size());
  allocated.Allocated(address + PAGE, PAGE, false);
  Check("memory allocated through Level Zero replaces the fragment of its bytes",
        allocated.AllocationAt(address) == 0 && allocated.AllocationAt(address + PAGE) != 0);
}

void TestPlainHostMemorySplit() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(3 * PAGE);
  const uint64_t address = AddressOf(memory);
  const auto whole = Range(address, memory.size());
  usm.SetCopyLimit(memory.size());
  usm.PlainUsed(address, memory.size());
  usm.Capture(whole);
  usm.Written(whole, 1, true, false);
  std::fill(memory.begin(), memory.end(), 7);
  driver.Ended[1000] = true;
  usm.Waited();

  // The next copy uses only the middle, crossing the original page boundaries.
  memory[12] = 8;
  usm.PlainUsed(address + 13, 2 * PAGE);
  Check("a smaller copy does not record the bytes the device wrote",
        usm.Capture(Range(address + 13, 2 * PAGE)).empty());
  Check("the prefix keeps host changes made before the split",
        Regions(usm.Capture(whole)) == Spans{{12, 1}});
  memory[PAGE + 31] = 9;
  usm.PlainUsed(address + PAGE, PAGE);
  Check("splitting again keeps the saved bytes of the middle",
        Regions(usm.Capture(whole)) == Spans{{31, 1}});
  memory.back() = 10;
  Check("the suffix keeps its saved bytes within the original copy limit",
        Regions(usm.Capture(whole)) == Spans{{PAGE - 14, 1}} && !usm.Failure());

  UsmMemoryService host(driver.Get());
  host.PlainUsed(address, memory.size());
  host.Capture(whole);
  host.PlainUsed(address + PAGE, PAGE);
  Check("a page-aligned split keeps hashes even without a copy", host.Capture(whole).empty());
}

void TestPlainHostSplitBetweenResolveAndReserve() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(3 * PAGE);
  const uint64_t address = AddressOf(memory);
  const auto whole = Range(address, memory.size());
  usm.SetCopyLimit(memory.size());
  usm.PlainUsed(address, memory.size());
  usm.Capture(whole);

  // Another thread's copy of the middle comes between the resolve and the reserve of an append.
  auto captured = usm.Resolve(whole);
  usm.PlainUsed(address + PAGE, PAGE);
  usm.Reserve(captured);
  usm.Written(captured, 1, true, false);
  std::fill(memory.begin(), memory.end(), 7);
  Check("a copy of part of a resolved fragment does not take the writer from its capture point",
        usm.Capture(whole).empty());

  auto cancelled = usm.Resolve(whole);
  usm.Unresolve(cancelled);
  usm.PlainUsed(address + 13, 16);
  Check("a capture point that never reserved lets the fragment split again",
        usm.Capture(whole).empty() && !usm.Failure());
}

void TestPlainHostSplitWords() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(32, 7);
  const uint64_t address = AddressOf(memory);
  const auto whole = Range(address, memory.size());
  constexpr uint64_t POINTER = 0x0000'7FF0'1234'5600;
  constexpr uint64_t OTHER = POINTER + (uint64_t{1} << 40);
  driver.Addresses.insert({POINTER, OTHER});
  usm.Placed(POINTER, PAGE);
  usm.SetCopyLimit(memory.size());
  usm.PlainUsed(address, memory.size());
  usm.Capture(whole);
  const auto store = [&](uint64_t value) { std::memcpy(&memory[8], &value, sizeof(value)); };
  const auto capturedWord = [&](const Reach& reach) {
    const auto updates = usm.Capture(reach);
    return Regions(updates) == Spans{{8, 8}} && updates[0].Address == address &&
           updates[0].Data == std::vector<uint8_t>(memory.begin() + 8, memory.begin() + 16);
  };

  store(POINTER);
  usm.Written(whole, 1, true, true);
  store(POINTER + 1);
  usm.PlainUsed(address + 13, memory.size() - 13);
  driver.Protected.insert(address);
  Check("a partial capture leaves the other fragment and its saved bytes alone",
        usm.Capture(Range(address + 13, memory.size() - 13)).empty() && !usm.Failure());
  driver.Protected.erase(address);
  Check("a split word that held a device-written address is recorded whole",
        capturedWord(whole) && usm.Capture(whole).empty());
  store(POINTER);
  Check("a new address changed only in the prefix is recorded whole", capturedWord(whole));
  store(OTHER);
  Check("a change only in the suffix includes the unchanged prefix", capturedWord(whole));
  const auto prefix = Range(address, 13);
  store(OTHER + 1);
  driver.Protected.insert(address + 13);
  Check("a narrow capture cannot read past its end to complete a pointer",
        Regions(usm.Capture(prefix)) == Spans{{8, 1}} && !usm.Failure());
  driver.Protected.erase(address + 13);
  Check("the next complete capture repairs the previously translated address",
        capturedWord(whole) && usm.Capture(whole).empty());

  usm.PlainUsed(address + 10, 1);
  store(POINTER);
  Reach reversed = Range(address + 13, memory.size() - 13);
  reversed.Add(whole);
  Check("one address across several fragments is recorded once in either reach order",
        capturedWord(reversed) && usm.Capture(whole).empty());
  usm.Placed(POINTER, PAGE);
  Check("an unchanged split address is recorded once after reuse",
        capturedWord(whole) && usm.Capture(whole).empty());
  store(0);
  Check("clearing an address across several fragments records one whole word", capturedWord(whole));
  memory[9] = 1;
  Check("a split non-address records only the changed byte",
        Regions(usm.Capture(whole)) == Spans{{9, 1}} && !usm.Failure());

  UsmMemoryService host(driver.Get());
  store(POINTER);
  host.PlainUsed(address, memory.size());
  host.PlainUsed(address + 13, memory.size() - 13);
  const auto first = host.Capture(whole);
  Check("a first page update includes the whole split address without duplicate suffix bytes",
        first.size() == 2 && first[0].Address == address &&
            first[0].Data == std::vector<uint8_t>(memory.begin(), memory.begin() + 16) &&
            first[1].Address == address + 13 && first[1].Regions[0].Offset == 3 &&
            first[1].Data == std::vector<uint8_t>(memory.begin() + 16, memory.end()) &&
            host.Capture(whole).empty());
  store(POINTER + 1);
  const auto cleared = host.Capture(whole);
  Check("a page without a copy replaces the whole address it used to hold",
        Regions(cleared) == Spans{{0, 16}} && host.Capture(whole).empty());
}

// Host memory of malloc that a command used, freed and allocated anew for a later command in
// the middle of it.
void TestPlainHostMemoryAllocatedAnew() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(4 * PAGE);
  const uint64_t address = AddressOf(memory);
  usm.PlainUsed(address, memory.size());
  usm.Capture(Range(address, memory.size()));
  const uint64_t used = address + PAGE + 10;
  usm.PlainUsed(used, PAGE);
  // The bytes before those the later command uses are no longer readable.
  driver.Protected.insert(address);
  const auto updates = usm.Capture(Range(used, PAGE));
  Check("a fragment that reaches past the bytes a later command uses is split at them",
        updates.size() == 1 && updates[0].Address == used && Regions(updates) == Spans{{0, PAGE}} &&
            !usm.Failure());
  Check("and the bytes outside them stay fragments",
        usm.AllocationAt(address) != 0 && usm.AllocationAt(used + PAGE) != 0);

  usm.Written(Range(used, PAGE), 1, true, false);
  const uint64_t pending = usm.AllocationAt(used);
  usm.PlainUsed(used + 8, 16);
  Check("a fragment commands may write is not split",
        usm.AllocationAt(used) == pending && usm.AllocationAt(used + 8) == 0);
}

void TestUsmFreeOfAnotherAllocation() {
  UsmMemoryService usm;
  std::vector<uint8_t> memory(64);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), false);
  const uint64_t freed = usm.AllocationAt(address);
  // Another thread got the memory from the driver as soon as it was freed.
  usm.Allocated(address, 32, true);
  const uint64_t later = usm.AllocationAt(address);
  Check("an allocation at the address of a freed one has another identity",
        freed != 0 && later != 0 && later != freed);
  usm.Freed(address, freed);
  Check("a free keeps the allocation another thread made at the same address",
        usm.Contains(address) && usm.AllocationAt(address) == later);
  usm.Freed(address, later);
  Check("a free forgets its own allocation",
        !usm.Contains(address) && usm.AllocationAt(address) == 0 && !usm.HasAllocations());
}

void TestKernelArgumentObjects() {
  auto& keys = HandleKeyService::Get();
  const auto image = reinterpret_cast<ze_image_handle_t>(uintptr_t{0x7100});
  const auto sampler = reinterpret_cast<ze_sampler_handle_t>(uintptr_t{0x7200});
  keys.SetKey(typeid(ze_image_handle_t), image, 41);
  keys.SetKey(typeid(ze_sampler_handle_t), sampler, 42);

  KernelArgumentValue imageArg(&image, sizeof(image), CaptureScope::Read);
  UpdateKernelArgumentObject(imageArg);
  Check("kernel arguments: an image",
        imageArg.Object == KernelArgumentObject::Image && imageArg.Key == 41);
  KernelArgumentValue samplerArg(&sampler, sizeof(sampler), CaptureScope::Read);
  UpdateKernelArgumentObject(samplerArg);
  Check("kernel arguments: a sampler",
        samplerArg.Object == KernelArgumentObject::Sampler && samplerArg.Key == 42);

  const uint64_t address = 0x7300;
  KernelArgumentValue other(&address, sizeof(address), CaptureScope::Read);
  UpdateKernelArgumentObject(other);
  Check("kernel arguments: another value is no object",
        other.Object == KernelArgumentObject::None && other.Key == 0 &&
            keys.TryGetKey(typeid(ze_image_handle_t), reinterpret_cast<const void*>(address)) == 0);
  const uint32_t number = 0x7100;
  KernelArgumentValue small(&number, sizeof(number), CaptureScope::Read);
  UpdateKernelArgumentObject(small);
  Check("kernel arguments: a value of another size is no object",
        small.Object == KernelArgumentObject::None);

  keys.RemoveHandle(typeid(ze_image_handle_t), image, 41);
  UpdateKernelArgumentObject(imageArg);
  Check("kernel arguments: a destroyed image is no object",
        imageArg.Object == KernelArgumentObject::None && imageArg.Key == 0);
}

bool RefusesExport(StructArrayArgument<ze_external_semaphore_ext_desc_t>& desc,
                   GITSKey commandKey) {
  try {
    UpdateExportKeys("zeDeviceImportExternalSemaphoreExt", desc, commandKey);
  } catch (const std::runtime_error&) {
    return true;
  }
  return false;
}

void TestMemoryExportsAfterAddressReuse() {
  auto& exports = stream::ExternalHandleService::Get();
  void* const first = reinterpret_cast<void*>(uintptr_t{0x7600});
  void* const second = reinterpret_cast<void*>(uintptr_t{0x7700});
  constexpr uint64_t OLD_RANGE = 41;
  constexpr uint64_t NEW_RANGE = 42;
  exports.AddRecordedExport(MemoryExportOwner(OLD_RANGE), 100, first, false);

  // The driver reused the address and the new allocation exported a KMT handle before the
  // recorder got the result of the old free.
  exports.AddRecordedExport(MemoryExportOwner(NEW_RANGE), 102, second, false);
  MemoryExportsReleased(OLD_RANGE);
  Check("exports: the old free releases only its allocation's handles",
        !exports.HasRecordedExport(first) && exports.GetRecordedExportKey(second, 103) == 102);
  MemoryExportsReleased(NEW_RANGE);
  Check("exports: the new free releases the replacement handle",
        !exports.HasRecordedExport(second));
}

void TestImportedWindowsHandles() {
  auto& exports = stream::ExternalHandleService::Get();
  void* const exported = reinterpret_cast<void*>(uintptr_t{0x7400});
  const stream::ObjectId owner = stream::MakeObjectId(stream::VulkanObjectKind::Semaphore, 5);
  exports.AddRecordedExport(owner, 100, exported, false);

  ze_external_semaphore_win32_ext_desc_t win32{};
  win32.stype = ZE_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_WIN32_EXT_DESC;
  win32.handle = exported;
  ze_external_semaphore_ext_desc_t semaphore{};
  semaphore.stype = ZE_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_EXT_DESC;
  semaphore.pNext = &win32;
  semaphore.flags = ZE_EXTERNAL_SEMAPHORE_EXT_FLAG_OPAQUE_WIN32;
  const auto exportKeyOf = [](const StructArrayArgument<ze_external_semaphore_ext_desc_t>& desc) {
    const auto* node = dynamic_cast<const ChainNodeOf<ze_external_semaphore_win32_ext_desc_t>*>(
        desc.Value[0].m_pNext.Next.get());
    return node != nullptr ? node->Value.m_handle.ExportKey : GITSKey{0};
  };

  StructArrayArgument<ze_external_semaphore_ext_desc_t> desc(&semaphore, 1, CaptureScope::All);
  Check("imported handles: the key of the export, in the chain",
        !RefusesExport(desc, 101) && exportKeyOf(desc) == 100);
  StructArrayArgument<ze_external_semaphore_ext_desc_t> earlier(&semaphore, 1, CaptureScope::All);
  Check("imported handles: an export after the import is refused", RefusesExport(earlier, 99));

  win32.handle = reinterpret_cast<void*>(uintptr_t{0x7500});
  StructArrayArgument<ze_external_semaphore_ext_desc_t> other(&semaphore, 1, CaptureScope::All);
  Check("imported handles: a handle no recorded command exported is refused",
        RefusesExport(other, 101));

  win32.handle = nullptr;
  win32.name = "semaphore";
  StructArrayArgument<ze_external_semaphore_ext_desc_t> named(&semaphore, 1, CaptureScope::All);
  Check("imported handles: an object the application named is refused", RefusesExport(named, 101));

  ze_external_memory_import_win32_handle_t memory{};
  memory.stype = ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMPORT_WIN32;
  memory.flags = ZE_EXTERNAL_MEMORY_TYPE_FLAG_OPAQUE_WIN32;
  memory.handle = exported;
  ze_device_mem_alloc_desc_t alloc{};
  alloc.stype = ZE_STRUCTURE_TYPE_DEVICE_MEM_ALLOC_DESC;
  alloc.pNext = &memory;
  StructArrayArgument<ze_device_mem_alloc_desc_t> allocArg(&alloc, 1, CaptureScope::All);
  UpdateExportKeys("zeMemAllocDevice", allocArg, 101);
  const auto* memoryNode =
      dynamic_cast<const ChainNodeOf<ze_external_memory_import_win32_handle_t>*>(
          allocArg.Value[0].m_pNext.Next.get());
  Check("imported handles: memory, in the chain of an allocation",
        memoryNode != nullptr && memoryNode->Value.m_handle.ExportKey == 100 &&
            !memoryNode->Value.m_name.HasValue);
  exports.RemoveRecordedExports(owner);
}

void TestHostMemoryExportsAreRefused() {
  auto& exports = stream::ExternalHandleService::Get();
  void* const handle = reinterpret_cast<void*>(uintptr_t{0x7800});
  ze_external_memory_export_win32_handle_t exported{};
  exported.stype = ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_EXPORT_WIN32;
  exported.flags = ZE_EXTERNAL_MEMORY_TYPE_FLAG_OPAQUE_WIN32;
  exported.handle = handle;
  ze_memory_allocation_properties_t properties{};
  properties.stype = ZE_STRUCTURE_TYPE_MEMORY_ALLOCATION_PROPERTIES;
  properties.pNext = &exported;
  for (const ze_memory_type_t type : {ZE_MEMORY_TYPE_HOST, ZE_MEMORY_TYPE_SHARED}) {
    properties.type = type;
    bool refused = false;
    try {
      CheckMemoryExport(&properties);
    } catch (const std::runtime_error&) {
      refused = true;
    }
    Check("exports: host and shared memory are refused",
          refused && !exports.HasRecordedExport(handle));
  }
}

} // namespace

} // namespace gits::levelzero

int main() {
  using namespace gits::levelzero;
  TestUsmPagesTheHostWrote();
  TestUsmDeviceWritesAreNotRecorded();
  TestUsmWaitsOnSignals();
  TestUsmWaitDuringSubmission();
  TestUsmScopedWaits();
  TestUsmAppendEvents();
  TestUsmBarrierEvents();
  TestUsmListWrites();
  TestUsmImportedMemory();
  TestUsmSynchronousAfterAsync();
  TestUsmMemoryTheDriverProtects();
  TestUsmMemoryMovedBeforeItWasCaptured();
  TestUsmReservedMemory();
  TestUsmMemoryBeingFreed();
  TestUsmHostWrites();
  TestUsmChangedBytes();
  TestUsmUnalignedWords();
  TestUsmReusedAddresses(false);
  TestUsmReusedAddresses(true);
  TestUsmCopiesFailClearly();
  TestUsmFaultReadWithoutTheLock();
#ifdef _WIN32
  TestUsmReadsWithoutTheLock();
  TestUsmSharedAccess();
  TestUsmWrapperException();
  TestUsmReserveWaitsForReads();
  TestUsmReadFaults();
  TestUsmParallelReadFaults();
  TestGraphPlainMemory();
#endif
  TestUsmReachOfKernels();
  TestUsmResidentMemory();
  TestUsmWrittenMemoryIsWhatWasCaptured();
  TestUsmFreeOfAnotherAllocation();
  TestPlainHostMemory();
  TestPlainHostMemorySplit();
  TestPlainHostSplitBetweenResolveAndReserve();
  TestPlainHostSplitWords();
  TestPlainHostMemoryAllocatedAnew();
  TestKernelArgumentObjects();
  TestMemoryExportsAfterAddressReuse();
  TestImportedWindowsHandles();
  TestHostMemoryExportsAreRefused();
  if (g_Failures != 0) {
    std::cout << g_Failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "All checks passed" << std::endl;
  return 0;
}
