// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "handleKeyService.h"
#include "usmMemoryService.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <set>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

// Tests what the recorder keeps about what the host wrote to host and shared memory, and the
// objects kernel arguments are, without a Level Zero driver and without a stream. Markers,
// kernels and handles are made-up numbers; nothing reads through them.

namespace gits::levelzero {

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
    driver.Readable = [this](uint64_t address, size_t) { return Protected.count(address) == 0; };
    driver.IsAddress = [this](uint64_t value) { return Addresses.count(value) != 0; };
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
      regions.emplace_back(region.Offset, region.Data.size());
    }
  }
  return regions;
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
            updates[0].Regions[0].Data[10] == 1 && updates[0].Regions[1].Data[PAGE + 99] == 3 &&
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
  Check("the marker is released once it ended", driver.Released.count(1000) == 1);
  Check("what the device wrote is not recorded", usm.Capture(kernel()).empty());
  memory[1] = 7;
  Check("what the host wrote after the wait is recorded alone",
        Regions(usm.Capture(kernel())) == Spans{{1, 1}});

  usm.Written(kernel(), 1, true, false);
  driver.Ended[1001] = true;
  memory[2] = 5;
  Check("a command found ended at a capture point wrote what changed",
        usm.Capture(kernel()).empty() && driver.Released.count(1001) == 1);

  memory[3] = 6;
  Check("a command that ended before its call returned wrote what changed",
        usm.Written(At(AddressOf(memory, 3)), 1, true, true) &&
            usm.Capture(At(AddressOf(memory))).empty() && driver.NextMarker == 1002);

  usm.Written(kernel(), 1, true, false);
  usm.Written(kernel(), 1, true, false);
  Check("a marker that supersedes stands for the earlier ones of its timeline",
        driver.Released.count(1002) == 1 && driver.Released.count(1003) == 0);
  usm.Written(kernel(), 2, false, false);
  usm.Written(kernel(), 2, false, false);
  Check("a marker that does not supersede stands for its commands only",
        driver.Released.count(1003) == 0 && driver.Released.count(1004) == 0 &&
            driver.Released.count(1005) == 0);
  driver.Ended[1005] = true;
  usm.Waited();
  memory[4] = 1;
  Check("memory stays pending until all its markers ended",
        driver.Released.count(1005) == 1 && usm.Capture(kernel()).empty());
  Free(usm, AddressOf(memory));
  Check("freed memory releases its markers",
        driver.Released.count(1003) == 1 && driver.Released.count(1004) == 1);

  Check("memory the service does not keep needs no marker",
        usm.Written(At(0x10), 1, true, false) && driver.NextMarker == 1006);
  driver.RefuseMarkers = true;
  usm.Allocated(AddressOf(memory), memory.size(), true);
  Check("a refused marker is reported", !usm.Written(kernel(), 1, true, false));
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
        Regions(usm.Capture(kernel())) == Spans{{1, 1}});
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
            updates[0].Regions[0].Data[0] == 2 && updates[0].Regions[1].Data[0] == 3);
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
        Regions(field) == Spans{{800, 1}} && field[0].Regions[0].Data[0] == 9);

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
  // An access faults on another thread while the service holds its lock.
  usmDriver.Readable = [&](uint64_t, size_t) {
    if (faultAt != 0) {
      std::thread([&] { service->Faulted(std::exchange(faultAt, 0)); }).join();
    }
    return true;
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
  Check("a fault copies shared memory", faulted.Faulted(AddressOf(memory, 8)));
  memory[1] = 1;
  Check("the host's write after the fault is recorded alone",
        Regions(faulted.Capture(At(AddressOf(memory)))) == Spans{{1, 1}});
  for (const size_t at : {PAGE + 8, PAGE + 64}) {
    memory[at - 8] = 2;
    Check("later faults copy again, the last into the copy the one before replaced",
          faulted.Faulted(AddressOf(memory, 8)));
    memory[at] = 3;
    Check("and the host's write after each is recorded alone",
          Regions(faulted.Capture(At(AddressOf(memory)))) == Spans{{at, 1}});
  }
  faultAt = AddressOf(memory, 8);
  faulted.Capture(At(AddressOf(memory)));
  Check("a fault the service had no lock for is a failure", faulted.Failure().has_value());
}

// A fault the service had no lock for once it read the memory keeps nothing it read, and the
// recording stops.
void TestUsmFaultReadWithoutTheLock() {
  constexpr size_t SIZE = 16 << 20;
  FakeUsmDriver driver;
  UsmDriver usmDriver = driver.Get();
  UsmMemoryService* service = nullptr;
  std::vector<uint8_t> memory(SIZE);
  std::atomic<bool> hold{false};
  std::atomic<std::thread::id> holderId;
  std::thread holder;
  usmDriver.Readable = [&](uint64_t, size_t) {
    if (hold.exchange(false)) {
      // The fault holds the lock; the other thread takes it while the fault reads the memory.
      holder = std::thread([&] {
        holderId = std::this_thread::get_id();
        service->Capture(At(AddressOf(memory)));
      });
    } else if (std::this_thread::get_id() == holderId.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return true;
  };
  UsmMemoryService usm(usmDriver);
  service = &usm;
  usm.SetCopyLimit(SIZE);
  usm.Allocated(AddressOf(memory), SIZE, true);
  hold = true;
  Check("a fault the service had no lock for after the read keeps no hashes",
        !usm.Faulted(AddressOf(memory)));
  holder.join();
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
  usm.Allocated(AddressOf(first), first.size(), true);
  usm.Allocated(AddressOf(second), second.size(), true);
  Reach resident;
  resident.Resident = true;
  usm.MadeResident(AddressOf(first), first.size());

  const UsmMemoryService::Captured captured = usm.Resolve(resident);
  ++first[0];
  Check("the capture point records the resident memory",
        usm.Capture(resident).size() == 1 && captured.size() == 1);
  ++second[0];
  usm.MadeResident(AddressOf(second), second.size());
  usm.Written(captured, 1, true, false);
  Check("memory made resident after the capture point is not pending",
        Regions(usm.Capture(At(AddressOf(second)))) == Spans{{0, second.size()}});
  ++first[1];
  Check("memory the capture point reached is pending", usm.Capture(resident).empty());

  const UsmMemoryService::Captured freed = usm.Resolve(At(AddressOf(second)));
  Free(usm, AddressOf(second));
  usm.Allocated(AddressOf(second), second.size(), true);
  Check("an allocation freed since the capture point is left out",
        usm.Written(freed, 1, true, false) && driver.NextMarker == 1001);
}

Reach Range(uint64_t address, size_t size) {
  Reach reach;
  reach.Ranges.emplace_back(address, address + size);
  return reach;
}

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
            grown[0].Regions[0].Data.size() == 100 &&
            grown[1].Regions[0].Data.size() == PAGE - 100);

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

} // namespace

} // namespace gits::levelzero

int main() {
  using namespace gits::levelzero;
  TestUsmPagesTheHostWrote();
  TestUsmDeviceWritesAreNotRecorded();
  TestUsmMemoryTheDriverProtects();
  TestUsmHostWrites();
  TestUsmChangedBytes();
  TestUsmUnalignedWords();
  TestUsmReusedAddresses(false);
  TestUsmReusedAddresses(true);
  TestUsmCopiesFailClearly();
  TestUsmFaultReadWithoutTheLock();
#ifdef _WIN32
  TestUsmReadsWithoutTheLock();
#endif
  TestUsmReachOfKernels();
  TestUsmResidentMemory();
  TestUsmWrittenMemoryIsWhatWasCaptured();
  TestUsmFreeOfAnotherAllocation();
  TestPlainHostMemory();
  TestKernelArgumentObjects();
  if (g_Failures != 0) {
    std::cout << g_Failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "All checks passed" << std::endl;
  return 0;
}
