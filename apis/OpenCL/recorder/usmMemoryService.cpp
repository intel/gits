// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "usmMemoryService.h"

#include <xxhash.h>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <execution>
#include <iterator>
#include <memory>
#include <new>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>

namespace gits::opencl {

namespace {

uint64_t HashPage(const uint8_t* data, size_t size) {
  return XXH3_64bits(data, size);
}

// The hash of `size` zero bytes, at most a page.
uint64_t ZeroHash(size_t size) {
  static const uint8_t zeros[UsmMemoryService::PAGE_SIZE]{};
  return HashPage(zeros, size);
}

size_t PageCount(size_t size) {
  return (size + UsmMemoryService::PAGE_SIZE - 1) / UsmMemoryService::PAGE_SIZE;
}

// The bytes of the page `page` of an allocation of `size` bytes.
size_t PageBytes(size_t size, size_t page) {
  return std::min(UsmMemoryService::PAGE_SIZE, size - page * UsmMemoryService::PAGE_SIZE);
}

const uint8_t* Bytes(uint64_t address) {
  return reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(address));
}

// Whether the calling thread holds the lock of a service or reads memory for it, where a fault of
// its own access must not take the lock again.
thread_local bool t_InService = false;

// The reads without the lock the calling thread is in, by the addresses and identities of their
// allocations: the driver may run a callback of the application on the thread during a read
// through a device, which cannot wait for them.
thread_local std::vector<std::pair<uint64_t, uint64_t>> t_Reads;

size_t ReadsOfThread(uint64_t address, uint64_t id) {
  return std::count(t_Reads.begin(), t_Reads.end(), std::pair{address, id});
}

// The callbacks of the application the calling thread runs (CallbackScope).
thread_local size_t t_Callbacks = 0;

// The hashes of the pages of the `size` bytes `bytes`, one for each of `hashes`. Memory of at
// least PARALLEL_PAGES pages is hashed on all cores, which read it about twice as fast as one
// (see usmMemoryService.h).
void HashPages(const uint8_t* bytes, size_t size, std::vector<uint64_t>& hashes) {
  constexpr size_t PARALLEL_PAGES = 1024;
  const auto hash = [&](uint64_t& each) {
    const size_t page = &each - hashes.data();
    each = HashPage(bytes + page * UsmMemoryService::PAGE_SIZE, PageBytes(size, page));
  };
  if (hashes.size() < PARALLEL_PAGES) {
    std::for_each(hashes.begin(), hashes.end(), hash);
    return;
  }
  std::for_each(std::execution::par, hashes.begin(), hashes.end(), [&](uint64_t& each) {
    // A fault of the read is one of the service on every thread that reads (see Faulted).
    const bool inService = std::exchange(t_InService, true);
    hash(each);
    t_InService = inService;
  });
}

// Copies the `size` bytes at `source` to `copy` and hashes each page of the copy, which is still
// in the cache.
void CopyPages(const uint8_t* source, uint8_t* copy, size_t size, std::vector<uint64_t>& hashes) {
  for (size_t page = 0; page < hashes.size(); ++page) {
    const size_t offset = page * UsmMemoryService::PAGE_SIZE;
    const size_t bytes = PageBytes(size, page);
    std::memcpy(copy + offset, source + offset, bytes);
    hashes[page] = HashPage(copy + offset, bytes);
  }
}

// `size` bytes of memory for a copy, not initialized, or null if there is no such memory.
std::unique_ptr<uint8_t[]> NewCopy(size_t size) {
  try {
    return std::make_unique_for_overwrite<uint8_t[]>(size);
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}

using Regions = std::vector<UsmMemoryService::Update::Region>;

// Appends the `size` bytes `data` at `offset`, merged into the last region if it ends there.
void AddRegion(Regions& regions, size_t offset, const uint8_t* data, size_t size) {
  if (!regions.empty() && regions.back().Offset + regions.back().Data.size() == offset) {
    regions.back().Data.insert(regions.back().Data.end(), data, data + size);
  } else {
    regions.push_back({offset, std::vector<uint8_t>(data, data + size)});
  }
}

using Ranges = std::vector<std::pair<uint64_t, uint64_t>>;

// Whether `value` is in one of `ranges` or at its end.
bool PointsInto(uint64_t value, const Ranges& ranges) {
  return std::any_of(ranges.begin(), ranges.end(), [&](const auto& range) {
    return value - range.first <= range.second - range.first;
  });
}

// Whether an aligned 8-byte word of the `size` bytes `data`, which start aligned, is in one of
// `ranges`.
bool HoldsAddressIn(const uint8_t* data, size_t size, const Ranges& ranges) {
  for (size_t word = 0; word + sizeof(uint64_t) <= size; word += sizeof(uint64_t)) {
    uint64_t value{};
    std::memcpy(&value, data + word, sizeof(value));
    if (PointsInto(value, ranges)) {
      return true;
    }
  }
  return false;
}

// Appends the bytes of the `size` bytes `data` at `offset`, which is aligned, that differ from
// `copy`, and whole each 8-byte word that differs and holds an address in either, or that holds
// an address of the memory allocated again, `reused` (see UsmMemoryService).
void AddChangedBytes(Regions& regions,
                     size_t offset,
                     const uint8_t* data,
                     const uint8_t* copy,
                     size_t size,
                     const std::function<bool(uint64_t)>& isAddress,
                     const Ranges& reused) {
  constexpr size_t WORD = sizeof(uint64_t);
  for (size_t word = 0; word < size; word += WORD) {
    const size_t bytes = std::min(WORD, size - word);
    const bool same = std::memcmp(data + word, copy + word, bytes) == 0;
    if (same && reused.empty()) {
      continue;
    }
    if (bytes == WORD && isAddress) {
      uint64_t now{};
      uint64_t before{};
      std::memcpy(&now, data + word, WORD);
      std::memcpy(&before, copy + word, WORD);
      if (same ? PointsInto(now, reused) && isAddress(now) : isAddress(now) || isAddress(before)) {
        AddRegion(regions, offset + word, data + word, WORD);
        continue;
      }
    }
    if (same) {
      continue;
    }
    for (size_t byte = word; byte < word + bytes; ++byte) {
      if (data[byte] != copy[byte]) {
        AddRegion(regions, offset + byte, data + byte, 1);
      }
    }
  }
}

std::string WithOption(const std::string& reason) {
  return reason + " Setting OpenCL.Recorder.UsmHostWritesOnly to false records each page the "
                  "host wrote whole instead, with what a device wrote to it, which can hide the "
                  "results of the replay.";
}

// Takes `lock` unless other threads hold it for 10 ms (see UsmMemoryService::Faulted).
bool TryLockBriefly(std::unique_lock<std::mutex>& lock) {
  const auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(10);
  while (!lock.try_lock()) {
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::yield();
  }
  return true;
}

} // namespace

// The lock of a service. The service calls no driver while it holds it: the driver may call a
// callback of the application, which may call OpenCL. Unlocking releases the events the service
// stopped holding meanwhile (m_Unreferenced).
class UsmMemoryService::Lock {
public:
  explicit Lock(UsmMemoryService& service) : m_Service(service), m_Lock(service.m_Mutex) {
    t_InService = true;
  }
  ~Lock() {
    Unlock();
  }
  Lock(const Lock&) = delete;
  Lock& operator=(const Lock&) = delete;

  void Unlock() {
    if (!m_Lock.owns_lock()) {
      return;
    }
    const std::vector<cl_event> unreferenced = std::exchange(m_Service.m_Unreferenced, {});
    std::function<void(cl_event)> release;
    if (!unreferenced.empty()) {
      release = m_Service.m_Driver.ReleaseEvent;
    }
    t_InService = false;
    m_Lock.unlock();
    if (release) {
      for (const cl_event event : unreferenced) {
        release(event);
      }
    }
  }

  void Relock() {
    m_Lock.lock();
    t_InService = true;
  }

  // Waits for `condition` without the lock, or for 1 ms.
  void WaitFor(std::condition_variable& condition) {
    condition.wait_for(m_Lock, std::chrono::milliseconds(1));
  }

private:
  UsmMemoryService& m_Service;
  std::unique_lock<std::mutex> m_Lock;
};

UsmMemoryService& UsmMemoryService::Get() {
  static UsmMemoryService* instance = new UsmMemoryService();
  return *instance;
}

void UsmMemoryService::SetDriver(UsmDriver driver) {
  const std::lock_guard lock(m_Mutex);
  m_Driver = std::move(driver);
}

void UsmMemoryService::SetHostWritesOnly(bool enabled, size_t limit) {
  const std::lock_guard lock(m_Mutex);
  m_HostWritesOnly = enabled;
  m_CopyLimit = limit;
}

std::optional<std::string> UsmMemoryService::Failure() {
  const std::lock_guard lock(m_Mutex);
  CheckMissedFaultsLocked();
  return m_Failure;
}

void UsmMemoryService::Fail(std::string why) {
  const std::lock_guard lock(m_Mutex);
  if (!m_Failure) {
    m_Failure = std::move(why);
  }
}

UsmMemoryService::CallbackScope::CallbackScope() : m_InService(std::exchange(t_InService, false)) {
  ++t_Callbacks;
}

UsmMemoryService::CallbackScope::~CallbackScope() {
  --t_Callbacks;
  t_InService = m_InService;
}

bool UsmMemoryService::CallbackScope::Active() {
  return t_Callbacks != 0;
}

bool UsmMemoryService::HasAllocations() const {
  return m_Count.load(std::memory_order_relaxed) != 0;
}

uint64_t UsmMemoryService::Allocated(uint64_t address,
                                     size_t size,
                                     bool shared,
                                     const std::function<void(uint64_t)>& published) {
  const Lock lock(*this);
  PlacedLocked(address, size);
  auto it = m_Allocations.lower_bound(address);
  if (it != m_Allocations.begin()) {
    const auto before = std::prev(it);
    if (address - before->first < before->second.Size) {
      EraseLocked(before);
    }
  }
  const uint64_t extent = std::max<uint64_t>(size, 1);
  while (it != m_Allocations.end() && it->first - address < extent) {
    it = EraseLocked(it);
  }
  Allocation allocation;
  allocation.Size = size;
  allocation.Shared = shared;
  allocation.Id = ++m_LastId;
  allocation.Reused = m_ReusedBase + m_Reused.size();
  const size_t pages = PageCount(size);
  allocation.Hashes.assign(pages, ZeroHash(PAGE_SIZE));
  if (pages != 0 && size % PAGE_SIZE != 0) {
    allocation.Hashes.back() = ZeroHash(size % PAGE_SIZE);
  }
  const uint64_t id = allocation.Id;
  if (published) {
    published(id);
  }
  m_Allocations[address] = std::move(allocation);
  m_Count.store(m_Allocations.size(), std::memory_order_relaxed);
  return id;
}

uint64_t UsmMemoryService::AllocatedForMemObject(uint64_t address, size_t size, GITSKey memObject) {
  // No device wrote the memory yet, so it needs no copy (see SetHostWritesOnly).
  std::vector<uint64_t> hashes(PageCount(size));
  HashPages(Bytes(address), size, hashes);
  const Lock lock(*this);
  const auto next = m_Allocations.lower_bound(address);
  if ((next != m_Allocations.end() && next->first - address < std::max<uint64_t>(size, 1)) ||
      (next != m_Allocations.begin() &&
       address - std::prev(next)->first < std::prev(next)->second.Size)) {
    return 0;
  }
  Allocation allocation;
  allocation.Size = size;
  allocation.MemObject = memObject;
  allocation.Id = ++m_LastId;
  allocation.Reused = m_ReusedBase + m_Reused.size();
  allocation.Hashes = std::move(hashes);
  const uint64_t id = allocation.Id;
  m_Allocations[address] = std::move(allocation);
  m_Count.store(m_Allocations.size(), std::memory_order_relaxed);
  return id;
}

void UsmMemoryService::Placed(uint64_t address, size_t size) {
  const Lock lock(*this);
  PlacedLocked(address, size);
}

void UsmMemoryService::PlacedLocked(uint64_t address, size_t size) {
  constexpr size_t MAX_REUSED = 256;
  const uint64_t end = address + std::max<uint64_t>(size, 1);
  uint64_t begin = address;
  uint64_t last = end;
  bool reused = false;
  auto it = m_Placed.upper_bound(address);
  if (it != m_Placed.begin() && std::prev(it)->second >= address) {
    --it;
  }
  while (it != m_Placed.end() && it->first <= end) {
    reused = reused || (it->first < end && it->second > address);
    begin = std::min(begin, it->first);
    last = std::max(last, it->second);
    it = m_Placed.erase(it);
  }
  m_Placed[begin] = last;
  if (!reused) {
    return;
  }
  if (m_Reused.size() == MAX_REUSED) {
    std::pair<uint64_t, uint64_t> all = m_Reused.front();
    for (const auto& [from, to] : m_Reused) {
      all = {std::min(all.first, from), std::max(all.second, to)};
    }
    m_ReusedBase += m_Reused.size() - 1;
    m_Reused.assign(1, all);
  }
  m_Reused.emplace_back(address, end);
}

void UsmMemoryService::Freed(uint64_t address) {
  const Lock lock(*this);
  const auto it = m_Allocations.find(address);
  if (it != m_Allocations.end()) {
    EraseLocked(it);
  }
}

uint64_t UsmMemoryService::AllocationAt(uint64_t address) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Allocations.find(address);
  return it != m_Allocations.end() && it->second.MemObject == 0 ? it->second.Id : 0;
}

size_t UsmMemoryService::UnwaitedReadsLocked(uint64_t address, uint64_t id) const {
  const size_t own = ReadsOfThread(address, id);
  // Reads from the host run no callback, so in one the read of the thread is that through a
  // device.
  if (own == 0 && t_Callbacks != 0 && m_ReadingThroughDevice == std::pair{address, id}) {
    return 1;
  }
  return own;
}

uint64_t UsmMemoryService::Freeing(uint64_t address) {
  Lock lock(*this);
  for (;;) {
    CheckMissedFaultsLocked();
    const auto it = m_Allocations.find(address);
    if (it == m_Allocations.end() || it->second.MemObject != 0) {
      return 0;
    }
    if (UnwaitedReadsLocked(address, it->second.Id) != 0) {
      ++it->second.Generation;
      throw std::runtime_error(
          "A callback of the application, which the driver ran while the OpenCL recorder read "
          "host or shared memory of cl_intel_unified_shared_memory, frees that memory, which the "
          "read may still use. The recording stops here, before the free.");
    }
    it->second.Freeing = true;
    if (it->second.Reads == 0) {
      return it->second.Id;
    }
    lock.WaitFor(m_ReadsEnded);
  }
}

void UsmMemoryService::NotFreed(uint64_t address, uint64_t id) {
  Lock lock(*this);
  const auto it = m_Allocations.find(address);
  if (it == m_Allocations.end() || it->second.Id != id) {
    return;
  }
  it->second.Freeing = false;
  if (it->second.Stale && it->second.Pending.empty()) {
    CheckMissedFaultsLocked();
    std::vector<Update> none;
    Read(lock, address, id, false, none);
  }
}

void UsmMemoryService::Freed(uint64_t address, uint64_t id) {
  const Lock lock(*this);
  const auto it = m_Allocations.find(address);
  if (it != m_Allocations.end() && it->second.Id == id) {
    EraseLocked(it);
  }
}

bool UsmMemoryService::Contains(uint64_t address) {
  const std::lock_guard lock(m_Mutex);
  const auto it = FindLocked(address);
  return it != m_Allocations.end() && it->second.MemObject == 0;
}

void UsmMemoryService::SetKernelArg(GITSKey kernel, uint32_t index, uint64_t address) {
  const std::lock_guard lock(m_Mutex);
  m_Kernels[kernel].Args[index] = address;
}

void UsmMemoryService::ClearKernelArg(GITSKey kernel, uint32_t index) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Kernels.find(kernel);
  if (it != m_Kernels.end()) {
    it->second.Args.erase(index);
  }
}

void UsmMemoryService::SetKernelPointers(GITSKey kernel,
                                         cl_kernel_exec_info name,
                                         std::vector<uint64_t> addresses) {
  const std::lock_guard lock(m_Mutex);
  auto& reach = m_Kernels[kernel];
  (name == CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL ? reach.UsmPointers : reach.SvmPointers) =
      std::move(addresses);
}

void UsmMemoryService::SetIndirectAccess(GITSKey kernel, bool shared, bool enabled) {
  const std::lock_guard lock(m_Mutex);
  auto& reach = m_Kernels[kernel];
  (shared ? reach.IndirectShared : reach.IndirectHost) = enabled;
}

void UsmMemoryService::CloneKernel(GITSKey kernel, GITSKey clone) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Kernels.find(kernel);
  if (it != m_Kernels.end()) {
    const KernelReach reach = it->second;
    m_Kernels[clone] = reach;
  }
}

void UsmMemoryService::RemoveKernel(GITSKey kernel) {
  const std::lock_guard lock(m_Mutex);
  m_Kernels.erase(kernel);
}

std::vector<UsmMemoryService::Update> UsmMemoryService::CaptureKernel(GITSKey kernel,
                                                                      bool memObjects) {
  return Capture(
      [this, kernel, memObjects] { return MemObjectsIf(memObjects, ReachLocked(kernel)); });
}

std::vector<UsmMemoryService::Update> UsmMemoryService::CaptureAt(uint64_t address,
                                                                  bool memObjects) {
  return Capture(
      [this, address, memObjects] { return MemObjectsIf(memObjects, AllocationLocked(address)); });
}

UsmMemoryService::Captured UsmMemoryService::ResolveKernel(GITSKey kernel) {
  const Lock lock(*this);
  return ResolveLocked(MemObjectsIf(false, ReachLocked(kernel)), ReachLocked(kernel, true));
}

UsmMemoryService::Captured UsmMemoryService::ResolveAt(uint64_t address) {
  const Lock lock(*this);
  const auto allocation = MemObjectsIf(false, AllocationLocked(address));
  return ResolveLocked(allocation, allocation);
}

UsmMemoryService::Captured UsmMemoryService::ResolveLocked(
    const std::vector<Allocations::iterator>& reach,
    const std::vector<Allocations::iterator>& surely) {
  Captured captured;
  for (const auto allocation : reach) {
    captured.push_back({allocation->first, allocation->second.Id,
                        std::find(surely.begin(), surely.end(), allocation) != surely.end()});
  }
  return captured;
}

void UsmMemoryService::Reserve(const Captured& captured) {
  if (captured.empty()) {
    return;
  }
  Lock lock(*this);
  for (const auto& [address, id, surely] : captured) {
    const auto it = m_Allocations.find(address);
    if (it != m_Allocations.end() && it->second.Id == id) {
      ++(surely ? it->second.Reserved : it->second.MaybeReserved);
      if (UnwaitedReadsLocked(address, id) != 0) {
        ++it->second.Generation;
      }
    }
  }
  for (;;) {
    CheckMissedFaultsLocked();
    const auto allocations = FindCapturedLocked(captured);
    if (std::none_of(allocations.begin(), allocations.end(), [this](const auto allocation) {
          return allocation->second.Reads >
                 UnwaitedReadsLocked(allocation->first, allocation->second.Id);
        })) {
      return;
    }
    lock.WaitFor(m_ReadsEnded);
  }
}

void UsmMemoryService::Unreserve(const Captured& captured) {
  if (captured.empty()) {
    return;
  }
  Lock lock(*this);
  UnreserveLocked(lock, captured);
}

void UsmMemoryService::UnreserveLocked(Lock& lock, const Captured& captured) {
  for (const auto& [address, id, surely] : captured) {
    const auto it = m_Allocations.find(address);
    if (it == m_Allocations.end() || it->second.Id != id) {
      continue;
    }
    size_t& reserved = surely ? it->second.Reserved : it->second.MaybeReserved;
    if (reserved != 0) {
      --reserved;
    }
  }
  std::vector<std::pair<uint64_t, uint64_t>> stale;
  for (const auto allocation : FindCapturedLocked(captured)) {
    if (allocation->second.Stale && allocation->second.Pending.empty()) {
      stale.emplace_back(allocation->first, allocation->second.Id);
    }
  }
  if (stale.empty()) {
    return;
  }
  CheckMissedFaultsLocked();
  std::vector<Update> none;
  for (const auto& [address, id] : stale) {
    Read(lock, address, id, false, none);
  }
}

std::vector<UsmMemoryService::Allocations::iterator> UsmMemoryService::FindCapturedLocked(
    const Captured& captured) {
  std::vector<Allocations::iterator> found;
  for (const auto& [address, id, surely] : captured) {
    const auto it = m_Allocations.find(address);
    if (it != m_Allocations.end() && it->second.Id == id) {
      found.push_back(it);
    }
  }
  return found;
}

bool UsmMemoryService::WrittenByKernel(GITSKey kernel,
                                       cl_command_queue queue,
                                       GITSKey queueKey,
                                       cl_event event,
                                       bool ended,
                                       const Captured& reserved) {
  return Written([this, kernel] { return ReachLocked(kernel, true); }, queue, queueKey, event,
                 ended, reserved);
}

bool UsmMemoryService::WrittenAt(uint64_t address,
                                 cl_command_queue queue,
                                 GITSKey queueKey,
                                 cl_event event,
                                 bool ended,
                                 bool memObjects,
                                 const Captured& reserved) {
  return Written(
      [this, address, memObjects] { return MemObjectsIf(memObjects, AllocationLocked(address)); },
      queue, queueKey, event, ended, reserved);
}

void UsmMemoryService::WrittenThroughPointer(uint64_t address, uint64_t source, bool ended) {
  const std::lock_guard lock(m_Mutex);
  const auto it = FindLocked(address);
  if (it != m_Allocations.end() && it->second.MemObject != 0 &&
      (source == 0 || FindLocked(source) != it)) {
    it->second.PointerWritten = true;
    it->second.PointerWriteRunning |= !ended;
    // A read of the memory meanwhile may have missed what the command wrote.
    ++it->second.Generation;
  }
}

bool UsmMemoryService::RehashedLocked(Allocation& allocation) {
  if (allocation.PointerWriteRunning && !m_Failure) {
    m_Failure = "A command that does not block wrote through a pointer to the memory of the "
                "memory object O" +
                std::to_string(allocation.MemObject) +
                ", created with CL_MEM_USE_HOST_PTR, what it read from other memory, and a "
                "command that writes the object ended before the OpenCL recorder recorded it. "
                "The command may still write the memory then, and the replay does not write "
                "through the pointer into the memory, so the stream could lack what the command "
                "wrote. The OpenCL recorder does not support such writes after a command that "
                "writes the object, without a wait for both between them.";
  }
  allocation.PointerWriteRunning = false;
  return !allocation.PointerWritten;
}

std::vector<UsmMemoryService::EventRecord> UsmMemoryService::TakeEventRecords(bool releases) {
  const std::lock_guard lock(m_Mutex);
  auto records = std::exchange(m_Kept, {});
  if (releases) {
    for (const uint64_t kept : std::exchange(m_Released, {})) {
      records.push_back({m_Driver.CreateCommandKeys(1), kept, 0, nullptr});
    }
  }
  return records;
}

void UsmMemoryService::CallbackSet(cl_event event) {
  Lock lock(*this);
  const auto queueOf = m_Driver.QueueOf;
  lock.Unlock();
  const cl_command_queue queue = queueOf ? queueOf(event) : nullptr;
  lock.Relock();
  for (auto& [address, allocation] : m_Allocations) {
    for (auto* commands : {&allocation.Pending, &allocation.Readers}) {
      for (auto& pending : *commands) {
        if (pending.Event == event || (queue != nullptr && pending.Queue == queue)) {
          pending.Callback = true;
        }
      }
    }
  }
}

void UsmMemoryService::Waited() {
  Lock lock(*this);
  Poll(lock, PinAllLocked());
  CheckMissedFaultsLocked();
  // Those another thread reads too, which may not keep its read.
  std::vector<std::pair<uint64_t, uint64_t>> stale;
  for (auto& [address, allocation] : m_Allocations) {
    DropEndedLocked(allocation.Readers, allocation.ReaderEventKeys);
    if (!allocation.Pending.empty() && !PollLocked(allocation) &&
        (m_HostWritesOnly || allocation.WriterEventKeys.empty())) {
      allocation.Stale = true;
    }
    if (allocation.Stale) {
      stale.emplace_back(address, allocation.Id);
    }
  }
  std::vector<Update> none;
  for (const auto& [address, id] : stale) {
    Read(lock, address, id, false, none);
  }
}

bool UsmMemoryService::Faulted(uint64_t address) {
  if (t_InService || !HasAllocations()) {
    return false;
  }
  // The access may be one of the driver, in a call that holds a lock of the driver, while a
  // thread in the service faults reading the memory and the handler of the driver waits for that
  // lock. Without the lock the pages keep their hashes, and the next update holds what the
  // device wrote as well.
  std::unique_lock lock(m_Mutex, std::defer_lock);
  if (!TryLockBriefly(lock)) {
    const std::lock_guard missedLock(m_MissedMutex);
    m_MissedFaults.emplace_back(address, false);
    return false;
  }
  auto it = FindLocked(address);
  if (it == m_Allocations.end() || !ReadableLocked(it->first, it->second)) {
    return false;
  }
  if (HostFaultedLocked(it->second)) {
    return false;
  }
  const uint64_t start = it->first;
  const size_t size = it->second.Size;
  const uint64_t id = it->second.Id;
  const uint64_t generation = it->second.Generation;
  std::unique_ptr<uint8_t[]> copy;
  if (m_HostWritesOnly && size != 0 && it->second.MemObject == 0) {
    copy = TakeCopyLocked(size);
  }
  ++it->second.Reads;
  lock.unlock();
  // All the pages: the driver made the whole allocation readable, and the device may have
  // written any of them. Other threads do not wait for the lock meanwhile.
  t_InService = true;
  std::vector<uint64_t> hashes(PageCount(size));
  if (copy) {
    CopyPages(Bytes(start), copy.get(), size, hashes);
  } else {
    HashPages(Bytes(start), size, hashes);
  }
  t_InService = false;
  if (!TryLockBriefly(lock)) {
    const std::lock_guard missedLock(m_MissedMutex);
    m_MissedFaults.emplace_back(address, true);
    m_MissedReads.emplace_back(start, id);
    if (copy) {
      m_MissedCopies.emplace_back(std::move(copy), size);
    }
    return false;
  }
  EndReadLocked(start, id);
  it = m_Allocations.find(start);
  if (it == m_Allocations.end() || it->second.Id != id || it->second.Generation != generation) {
    KeepSpareLocked(std::move(copy), size);
    return false;
  }
  if (RehashedLocked(it->second)) {
    it->second.Hashes = std::move(hashes);
  }
  if (copy) {
    KeepSpareLocked(std::exchange(it->second.Copy, std::move(copy)), size);
  }
  ++it->second.Generation;
  it->second.Stale = false;
  it->second.Sealed = false;
  return true;
}

bool UsmMemoryService::HostFaultedLocked(Allocation& allocation) {
  if (allocation.Stale || !allocation.Pending.empty()) {
    return false;
  }
  allocation.Sealed = false;
  ++allocation.Generation;
  return true;
}

void UsmMemoryService::EndReadLocked(uint64_t address, uint64_t id) {
  const auto it = m_Allocations.find(address);
  if (it != m_Allocations.end() && it->second.Id == id && it->second.Reads != 0 &&
      --it->second.Reads == 0) {
    m_ReadsEnded.notify_all();
  }
}

UsmMemoryService::Allocations::iterator UsmMemoryService::FindLocked(uint64_t address) {
  auto it = m_Allocations.upper_bound(address);
  if (it == m_Allocations.begin()) {
    return m_Allocations.end();
  }
  --it;
  return address - it->first < it->second.Size ? it : m_Allocations.end();
}

std::vector<UsmMemoryService::Allocations::iterator> UsmMemoryService::AllocationLocked(
    uint64_t address) {
  const auto it = FindLocked(address);
  if (it == m_Allocations.end()) {
    return {};
  }
  return {it};
}

std::vector<UsmMemoryService::Allocations::iterator> UsmMemoryService::MemObjectsIf(
    bool memObjects, std::vector<Allocations::iterator> allocations) {
  if (memObjects) {
    return allocations;
  }
  std::erase_if(allocations, [](Allocations::iterator it) { return it->second.MemObject != 0; });
  return allocations;
}

std::vector<UsmMemoryService::Update> UsmMemoryService::Capture(const Reach& reach) {
  Lock lock(*this);
  auto allocations = reach();
  if (Poll(lock, PinLocked(allocations))) {
    allocations = reach();
  }
  CheckMissedFaultsLocked();
  std::vector<std::pair<uint64_t, uint64_t>> reached;
  for (const auto allocation : allocations) {
    reached.emplace_back(allocation->first, allocation->second.Id);
  }
  std::vector<Update> updates;
  for (const auto& [address, id] : reached) {
    Read(lock, address, id, true, updates);
  }
  return updates;
}

bool UsmMemoryService::Written(const Reach& reach,
                               cl_command_queue queue,
                               GITSKey queueKey,
                               cl_event event,
                               bool ended,
                               const Captured& reserved) {
  Lock lock(*this);
  const auto allocations = reach();
  if (allocations.empty()) {
    UnreserveLocked(lock, reserved);
    return true;
  }
  if (ended) {
    std::vector<std::pair<uint64_t, uint64_t>> stale;
    for (const auto allocation : allocations) {
      if (allocation->second.Pending.empty() &&
          (m_HostWritesOnly || allocation->second.WriterEventKeys.empty())) {
        allocation->second.Stale = true;
      }
      if (allocation->second.Stale) {
        stale.emplace_back(allocation->first, allocation->second.Id);
      }
    }
    UnreserveLocked(lock, reserved);
    std::vector<Update> none;
    for (const auto& [address, id] : stale) {
      Read(lock, address, id, false, none);
    }
    return true;
  }
  // Without an event of the application, the application learns that the command ended only
  // from a command enqueued after it, which the marker completes before; so the marker also
  // stands for the earlier commands of the queue.
  const bool marker = event == nullptr;
  // Memory freed meanwhile, and that allocated at its place, are not those the command writes.
  Captured reached;
  for (const auto allocation : allocations) {
    reached.push_back({allocation->first, allocation->second.Id, true});
  }
  event = HoldCommandEvent(lock, queue, event);
  if (event == nullptr) {
    UnreserveLocked(lock, reserved);
    return false;
  }
  WrittenLocked(FindCapturedLocked(reached), queue, queueKey, event, marker);
  UnreserveLocked(lock, reserved);
  return true;
}

bool UsmMemoryService::ReadByCommandAt(uint64_t address,
                                       cl_command_queue queue,
                                       GITSKey queueKey,
                                       cl_event event) {
  Lock lock(*this);
  const auto read = AllocationLocked(address);
  if (read.empty()) {
    return true;
  }
  const bool marker = event == nullptr;
  const Captured reached = {{read[0]->first, read[0]->second.Id, true}};
  event = HoldCommandEvent(lock, queue, event);
  if (event == nullptr) {
    return false;
  }
  const auto allocations = FindCapturedLocked(reached);
  HoldLocked(event, allocations.size());
  if (allocations.empty()) {
    return true;
  }
  const uint64_t kept = KeepLocked(queueKey, marker ? nullptr : event, 1);
  auto& readers = allocations[0]->second.Readers;
  // As for WrittenLocked, the marker stands for the earlier readers of the queue.
  const bool callback = marker && DropQueueLocked(readers, queue);
  readers.push_back({queue, kept, event, callback});
  return true;
}

cl_event UsmMemoryService::HoldCommandEvent(Lock& lock, cl_command_queue queue, cl_event event) {
  if (event == nullptr) {
    const auto enqueueMarker = m_Driver.EnqueueMarker;
    lock.Unlock();
    event = enqueueMarker ? enqueueMarker(queue) : nullptr;
  } else {
    const auto retainEvent = m_Driver.RetainEvent;
    lock.Unlock();
    if (retainEvent) {
      retainEvent(event);
    }
  }
  lock.Relock();
  return event;
}

std::vector<UsmMemoryService::Allocations::iterator> UsmMemoryService::ReachLocked(
    GITSKey kernel, bool surelyOnly) {
  std::vector<Allocations::iterator> reached;
  const auto kernelIt = m_Kernels.find(kernel);
  if (kernelIt == m_Kernels.end() || m_Allocations.empty()) {
    return reached;
  }
  const KernelReach& reach = kernelIt->second;
  auto add = [&](Allocations::iterator allocation) {
    if (allocation != m_Allocations.end() &&
        std::find(reached.begin(), reached.end(), allocation) == reached.end()) {
      reached.push_back(allocation);
    }
  };
  for (const auto& [index, address] : reach.Args) {
    add(FindLocked(address));
  }
  for (const auto* list : {&reach.UsmPointers, &reach.SvmPointers}) {
    for (const uint64_t address : *list) {
      add(FindLocked(address));
    }
  }
  if (!surelyOnly && (reach.IndirectHost || reach.IndirectShared)) {
    for (auto it = m_Allocations.begin(); it != m_Allocations.end(); ++it) {
      if (it->second.MemObject == 0 &&
          (it->second.Shared ? reach.IndirectShared : reach.IndirectHost)) {
        add(it);
      }
    }
  }
  return reached;
}

void UsmMemoryService::Read(
    Lock& lock, uint64_t address, uint64_t id, bool capture, std::vector<Update>& updates) {
  // Another thread keeps a read of the allocation in the meantime only as often as it reads it.
  constexpr size_t ATTEMPTS = 16;
  for (size_t attempt = 0; attempt < ATTEMPTS;) {
    const auto it = m_Allocations.find(address);
    if (it == m_Allocations.end() || it->second.Id != id) {
      return;
    }
    Allocation& allocation = it->second;
    if (allocation.Reserved != 0 || allocation.Freeing) {
      return;
    }
    bool throughDevice = false;
    bool protectedMemory = false;
    if (capture) {
      // Commands that ended without the application having waited for them: it cannot know
      // they ended, so it wrote nothing since. With host writes only, a callback of an event
      // that told the application came after Waited.
      DropEndedLocked(allocation.Readers, allocation.ReaderEventKeys);
      const bool hadPending = !allocation.Pending.empty();
      if (hadPending && PollLocked(allocation)) {
        return;
      }
      if (hadPending && (m_HostWritesOnly || allocation.WriterEventKeys.empty())) {
        allocation.Stale = true;
      }
      // A read from the host while another thread enqueues commands that may use the memory
      // could move it back from the device.
      const bool readable = ReadableLocked(address, allocation);
      if (!readable || (allocation.Shared && allocation.MaybeReserved != 0)) {
        // Sealed memory holds what the last read found, in which addresses of memory allocated
        // again since are recorded again.
        const bool reusedSince = allocation.Reused < m_ReusedBase + m_Reused.size();
        if (allocation.Stale || (allocation.Sealed && !readable && !reusedSince) ||
            !m_Driver.ReadThroughDevice) {
          return;
        }
        throughDevice = true;
        protectedMemory = !readable;
      }
    } else {
      if (!allocation.Stale || !ReadableLocked(address, allocation)) {
        return;
      }
      // The host may write readable memory without a fault once the application waited, so the
      // memory is hashed now, through the device if another thread may use it.
      if (allocation.Shared && allocation.MaybeReserved != 0) {
        if (!m_Driver.ReadThroughDevice) {
          return;
        }
        throughDevice = true;
      }
    }
    // A callback of the application, which the driver may run in a release, may reserve, use or
    // free the memory: the releases come before the read, which decides again after them.
    if (!m_Unreferenced.empty()) {
      lock.Unlock();
      lock.Relock();
      continue;
    }
    if (throughDevice) {
      if (t_Callbacks != 0) {
        if (!m_Failure) {
          m_Failure = "The driver ran a callback of the application in which the OpenCL recorder "
                      "is to read shared memory of cl_intel_unified_shared_memory through a "
                      "device, as the driver moved it to a device or commands of another thread "
                      "may use it. The read blocks, which OpenCL leaves undefined in a callback, "
                      "so the recorder cannot tell what the host wrote to the memory.";
        }
        return;
      }
      if (m_ReadingThroughDevice) {
        lock.WaitFor(m_ReadsEnded);
        continue;
      }
      m_ReadingThroughDevice = std::pair{address, id};
    }
    PageRead read;
    read.Address = address;
    read.Id = id;
    read.Generation = allocation.Generation;
    read.Size = allocation.Size;
    read.Rehash = allocation.Stale;
    read.Copied = allocation.Copy != nullptr;
    read.ThroughDevice = throughDevice;
    read.Protected = protectedMemory;
    if (throughDevice) {
      read.ReadThroughDevice = m_Driver.ReadThroughDevice;
    }
    ++allocation.Reads;
    read.Hashes = allocation.Hashes;
    const uint64_t reused = m_ReusedBase + m_Reused.size();
    if (!read.Rehash && allocation.Reused < reused) {
      const size_t from = std::max(allocation.Reused, m_ReusedBase) - m_ReusedBase;
      read.Reused.assign(m_Reused.begin() + from, m_Reused.end());
      read.ReusedCount = reused;
    }
    if (read.Rehash && m_HostWritesOnly && !read.Copied && read.Size != 0 &&
        allocation.MemObject == 0) {
      read.Copy = TakeCopyLocked(read.Size);
    }
    t_Reads.emplace_back(address, id);
    ReadPages(lock, read);
    t_Reads.pop_back();
    if (throughDevice) {
      m_ReadingThroughDevice.reset();
      m_ReadsEnded.notify_all();
    }
    EndReadLocked(address, id);
    if (!read.Failure.empty()) {
      if (!m_Failure) {
        m_Failure = read.Failure;
      }
      return;
    }
    if (KeepReadLocked(read, updates)) {
      return;
    }
    ++attempt;
  }
  if (!m_Failure) {
    m_Failure = "Other threads hashed host or shared memory of cl_intel_unified_shared_memory "
                "again each time the OpenCL recorder read it, " +
                std::to_string(ATTEMPTS) +
                " times, so the recorder could not tell what the host wrote to it.";
  }
}

void UsmMemoryService::ReadPages(Lock& lock, PageRead& read) {
  lock.Unlock();
  t_InService = true;
  const uint8_t* bytes = Bytes(read.Address);
  std::unique_ptr<uint8_t[]> staged;
  if (read.ThroughDevice) {
    staged = NewCopy(read.Size);
    bool copied = false;
    if (staged) {
      // A callback the driver runs during the read reads nothing through a device either, also
      // one the recorder gave the driver as the application did; faults of the driver's own
      // accesses stay the service's.
      ++t_Callbacks;
      copied = read.ReadThroughDevice(read.Address, staged.get(), read.Size, read.Failure);
      --t_Callbacks;
    }
    if (!copied) {
      if (read.Failure.empty()) {
        read.Failure = "The OpenCL recorder could not copy shared memory the driver moved to a "
                       "device back through the device, so it cannot record what the host wrote "
                       "to the memory before.";
      }
      lock.Relock();
      return;
    }
    bytes = staged.get();
  }
  if (read.Copy) {
    CopyPages(bytes, read.Copy.get(), read.Size, read.Hashes);
  } else if (read.Rehash && !read.Copied) {
    HashPages(bytes, read.Size, read.Hashes);
  } else {
    std::vector<uint64_t> hashes(read.Hashes.size());
    HashPages(bytes, read.Size, hashes);
    uint8_t page[PAGE_SIZE];
    for (size_t index = 0; index < read.Hashes.size(); ++index) {
      const size_t offset = index * PAGE_SIZE;
      const size_t size = PageBytes(read.Size, index);
      const bool same = hashes[index] == read.Hashes[index];
      if (same && read.Reused.empty()) {
        continue;
      }
      // The hash and the bytes kept are the same, which the host may write meanwhile.
      std::memcpy(page, bytes + offset, size);
      if (same && !HoldsAddressIn(page, size, read.Reused)) {
        continue;
      }
      read.Hashes[index] = HashPage(page, size);
      if (read.Copied) {
        read.Changed.push_back(index);
        read.Bytes.insert(read.Bytes.end(), page, page + size);
      } else {
        AddRegion(read.Regions, offset, page, size);
      }
    }
  }
  lock.Relock();
}

bool UsmMemoryService::KeepReadLocked(PageRead& read, std::vector<Update>& updates) {
  // A fault missed while memory a device wrote was read would leave the host's write in hashes
  // taken after it.
  if (read.ThroughDevice || read.Rehash) {
    CheckMissedFaultsLocked();
  }
  const auto it = m_Allocations.find(read.Address);
  if (it == m_Allocations.end() || it->second.Id != read.Id) {
    KeepSpareLocked(std::move(read.Copy), read.Size);
    return true;
  }
  Allocation& allocation = it->second;
  // A command enqueued or found ended, or reserved, meanwhile changes what the read is for, as
  // does a fault of the host. An update of memory being freed would come after the free.
  if (allocation.Generation != read.Generation || allocation.Stale != read.Rehash ||
      allocation.Freeing ||
      (!read.Rehash && (!allocation.Pending.empty() || allocation.Reserved != 0))) {
    KeepSpareLocked(std::move(read.Copy), read.Size);
    return false;
  }
  allocation.Sealed =
      read.ThroughDevice && read.Protected && !ReadableLocked(read.Address, allocation);
  if (read.Rehash) {
    const bool rehashed = RehashedLocked(allocation);
    ++allocation.Generation;
    allocation.Stale = false;
    if (!rehashed) {
      KeepSpareLocked(std::move(read.Copy), read.Size);
      return false;
    }
    allocation.Hashes = std::move(read.Hashes);
    if (read.Copy) {
      KeepSpareLocked(std::exchange(allocation.Copy, std::move(read.Copy)), read.Size);
    } else if (allocation.Copy) {
      size_t at = 0;
      for (const size_t index : read.Changed) {
        const size_t size = PageBytes(read.Size, index);
        std::memcpy(allocation.Copy.get() + index * PAGE_SIZE, read.Bytes.data() + at, size);
        at += size;
      }
    }
    return true;
  }
  Update update;
  update.Address = read.Address;
  update.MemObject = allocation.MemObject;
  if (allocation.Copy) {
    size_t at = 0;
    for (const size_t index : read.Changed) {
      const size_t offset = index * PAGE_SIZE;
      const size_t size = PageBytes(read.Size, index);
      const uint8_t* written = read.Bytes.data() + at;
      at += size;
      uint8_t* copy = allocation.Copy.get() + offset;
      AddChangedBytes(update.Regions, offset, written, copy, size, m_Driver.IsAddress, read.Reused);
      std::memcpy(copy, written, size);
    }
  } else {
    update.Regions = std::move(read.Regions);
  }
  if (!read.Changed.empty() || !update.Regions.empty()) {
    ++allocation.Generation;
  }
  allocation.Reused = std::max(allocation.Reused, read.ReusedCount);
  allocation.Hashes = std::move(read.Hashes);
  allocation.PointerWritten = false;
  allocation.PointerWriteRunning = false;
  update.Events = std::move(allocation.WriterEventKeys);
  allocation.WriterEventKeys.clear();
  update.Events.insert(update.Events.end(), allocation.ReaderEventKeys.begin(),
                       allocation.ReaderEventKeys.end());
  allocation.ReaderEventKeys.clear();
  // The key of the update comes before the releases of the events it waits for.
  if (!update.Regions.empty() && m_Driver.CreateCommandKeys) {
    const uint64_t more = update.MemObject != 0 ? 2 * update.Regions.size() : 0;
    update.Key = m_Driver.CreateCommandKeys(1 + more);
    for (uint64_t i = 1; i <= more; ++i) {
      update.MoreKeys.push_back(update.Key + i);
    }
  }
  for (const uint64_t kept : update.Events) {
    ReleaseKeptLocked(kept);
  }
  if (!update.Regions.empty()) {
    updates.push_back(std::move(update));
  }
  return true;
}

void UsmMemoryService::WrittenLocked(const std::vector<Allocations::iterator>& allocations,
                                     cl_command_queue queue,
                                     GITSKey queueKey,
                                     cl_event event,
                                     bool marker) {
  HoldLocked(event, allocations.size());
  if (allocations.empty()) {
    return;
  }
  const uint64_t kept = KeepLocked(queueKey, marker ? nullptr : event, allocations.size());
  for (const auto allocation : allocations) {
    auto& pending = allocation->second.Pending;
    const bool callback = marker && DropQueueLocked(pending, queue);
    pending.push_back({queue, kept, event, callback});
  }
}

bool UsmMemoryService::DropQueueLocked(std::vector<PendingCommand>& commands,
                                       cl_command_queue queue) {
  bool callback = false;
  for (auto it = commands.begin(); it != commands.end();) {
    if (it->Queue == queue) {
      callback = callback || it->Callback;
      DropLocked(it->Event);
      ReleaseKeptLocked(it->Kept);
      it = commands.erase(it);
    } else {
      ++it;
    }
  }
  return callback;
}

std::vector<cl_event> UsmMemoryService::PinLocked(
    const std::vector<Allocations::iterator>& allocations) {
  std::vector<cl_event> pinned;
  for (const auto allocation : allocations) {
    for (const auto* commands : {&allocation->second.Pending, &allocation->second.Readers}) {
      for (const auto& pending : *commands) {
        const auto held = m_Events.find(pending.Event);
        if (held != m_Events.end() && !held->second.Ended &&
            std::find(pinned.begin(), pinned.end(), pending.Event) == pinned.end()) {
          ++held->second.Uses;
          pinned.push_back(pending.Event);
        }
      }
    }
  }
  return pinned;
}

std::vector<cl_event> UsmMemoryService::PinAllLocked() {
  std::vector<cl_event> pinned;
  for (auto& [event, held] : m_Events) {
    if (!held.Ended) {
      ++held.Uses;
      pinned.push_back(event);
    }
  }
  return pinned;
}

bool UsmMemoryService::Poll(Lock& lock, const std::vector<cl_event>& pinned) {
  if (pinned.empty()) {
    return false;
  }
  const auto ended = m_Driver.Ended;
  lock.Unlock();
  std::vector<uint8_t> ends(pinned.size());
  for (size_t i = 0; i < pinned.size(); ++i) {
    ends[i] = ended && ended(pinned[i]);
  }
  lock.Relock();
  for (size_t i = 0; i < pinned.size(); ++i) {
    const auto held = m_Events.find(pinned[i]);
    if (held != m_Events.end() && ends[i] != 0) {
      held->second.Ended = true;
    }
    DropLocked(pinned[i]);
  }
  return true;
}

bool UsmMemoryService::PollLocked(Allocation& allocation) {
  DropEndedLocked(allocation.Pending, allocation.WriterEventKeys);
  return !allocation.Pending.empty();
}

void UsmMemoryService::DropEndedLocked(std::vector<PendingCommand>& commands,
                                       std::vector<uint64_t>& callbackKeys) {
  for (auto it = commands.begin(); it != commands.end();) {
    const auto held = m_Events.find(it->Event);
    if (held != m_Events.end() && !held->second.Ended) {
      ++it;
      continue;
    }
    if (it->Callback) {
      callbackKeys.push_back(it->Kept);
    } else {
      ReleaseKeptLocked(it->Kept);
    }
    DropLocked(it->Event);
    it = commands.erase(it);
  }
}

void UsmMemoryService::HoldLocked(cl_event event, size_t uses) {
  const auto [held, inserted] = m_Events.try_emplace(event);
  // A reference of the service to an event it holds already is one too many.
  if (!inserted || uses == 0) {
    m_Unreferenced.push_back(event);
  }
  held->second.Uses += uses;
  if (held->second.Uses == 0) {
    m_Events.erase(held);
  }
}

void UsmMemoryService::DropLocked(cl_event event) {
  const auto held = m_Events.find(event);
  if (held == m_Events.end() || --held->second.Uses != 0) {
    return;
  }
  m_Events.erase(held);
  m_Unreferenced.push_back(event);
}

bool UsmMemoryService::ReadableLocked(uint64_t address, const Allocation& allocation) const {
  return !m_Driver.Readable || m_Driver.Readable(address, allocation.Size);
}

std::unique_ptr<uint8_t[]> UsmMemoryService::TakeCopyLocked(size_t size) {
  if (m_SpareSize == size) {
    m_SpareSize = 0;
    return std::move(m_Spare);
  }
  if (!CopyFitsLocked(size)) {
    return nullptr;
  }
  auto copy = NewCopy(size);
  if (copy) {
    m_CopyBytes += size;
  } else {
    NoMemoryLocked(size);
  }
  return copy;
}

void UsmMemoryService::NoMemoryLocked(size_t size) {
  if (!m_Failure) {
    m_Failure =
        WithOption("The OpenCL recorder has no memory for a copy of " + std::to_string(size) +
                   " bytes of host or shared memory of "
                   "cl_intel_unified_shared_memory a device may have written. Record "
                   "the stream on a system with more memory.");
  }
}

void UsmMemoryService::KeepSpareLocked(std::unique_ptr<uint8_t[]> copy, size_t size) {
  if (!copy) {
    return;
  }
  m_CopyBytes -= m_SpareSize;
  m_Spare = std::move(copy);
  m_SpareSize = size;
}

bool UsmMemoryService::CopyFitsLocked(size_t size) {
  if (size <= m_CopyLimit && m_CopyBytes <= m_CopyLimit - size) {
    return true;
  }
  if (!m_Failure) {
    m_Failure = WithOption(
        "Copies of host and shared memory of cl_intel_unified_shared_memory, which tell what "
        "the host wrote to it from what a device wrote, would take more than the " +
        std::to_string(m_CopyLimit >> 20) +
        " MiB the OpenCL recorder keeps them to. Record "
        "the stream on a system with more memory.");
  }
  return false;
}

void UsmMemoryService::CheckMissedFaultsLocked() {
  std::vector<std::pair<uint64_t, bool>> missed;
  std::vector<std::pair<uint64_t, uint64_t>> reads;
  std::vector<std::pair<std::unique_ptr<uint8_t[]>, size_t>> copies;
  {
    const std::lock_guard missedLock(m_MissedMutex);
    missed.swap(m_MissedFaults);
    reads.swap(m_MissedReads);
    copies.swap(m_MissedCopies);
  }
  for (const auto& [address, id] : reads) {
    EndReadLocked(address, id);
  }
  for (auto& [copy, size] : copies) {
    KeepSpareLocked(std::move(copy), size);
  }
  for (const auto& [address, toHash] : missed) {
    const auto it = FindLocked(address);
    if (it == m_Allocations.end() || !it->second.Shared) {
      continue;
    }
    Allocation& allocation = it->second;
    if (!toHash && HostFaultedLocked(allocation)) {
      continue;
    }
    if (m_Failure) {
      continue;
    }
    if (m_HostWritesOnly) {
      m_Failure = WithOption(
          "The host touched shared memory of cl_intel_unified_shared_memory that a device may "
          "have written while another thread kept the OpenCL recorder busy, so the recorder "
          "could not copy it first and cannot tell what the host wrote to it from what the "
          "device wrote.");
    } else if (allocation.Stale) {
      m_Failure = "The host touched shared memory of cl_intel_unified_shared_memory that a device "
                  "wrote while another thread kept the OpenCL recorder busy, so the recorder "
                  "could not hash it first and cannot tell which pages the host wrote.";
    }
  }
}

uint64_t UsmMemoryService::KeepLocked(GITSKey queueKey, cl_event event, size_t uses) {
  if (!m_Driver.CreateCommandKeys) {
    return 0;
  }
  const uint64_t key = m_Driver.CreateCommandKeys(1);
  m_Kept.push_back({key, 0, queueKey, event});
  m_KeptUses[key] = uses;
  return key;
}

void UsmMemoryService::ReleaseKeptLocked(uint64_t kept) {
  const auto it = m_KeptUses.find(kept);
  if (it == m_KeptUses.end() || --it->second != 0) {
    return;
  }
  m_KeptUses.erase(it);
  m_Released.push_back(kept);
}

void UsmMemoryService::ReleasePending(Allocation& allocation) {
  for (auto* commands : {&allocation.Pending, &allocation.Readers}) {
    for (const auto& pending : *commands) {
      DropLocked(pending.Event);
      ReleaseKeptLocked(pending.Kept);
    }
    commands->clear();
  }
  for (auto* keys : {&allocation.WriterEventKeys, &allocation.ReaderEventKeys}) {
    for (const uint64_t kept : *keys) {
      ReleaseKeptLocked(kept);
    }
    keys->clear();
  }
}

UsmMemoryService::Allocations::iterator UsmMemoryService::EraseLocked(
    Allocations::iterator allocation) {
  ReleasePending(allocation->second);
  if (allocation->second.Copy) {
    m_CopyBytes -= allocation->second.Size;
  }
  // The spare copy is most likely one of the allocation.
  if (m_SpareSize != 0 && m_SpareSize == allocation->second.Size) {
    m_CopyBytes -= m_SpareSize;
    m_Spare.reset();
    m_SpareSize = 0;
  }
  const auto next = m_Allocations.erase(allocation);
  m_Count.store(m_Allocations.size(), std::memory_order_relaxed);
  return next;
}

bool StatusTellsEnd(const InfoQueryArgument& value) {
  if (!value.HasValue || value.Data.size() < sizeof(cl_int)) {
    return false;
  }
  cl_int status = CL_QUEUED;
  std::memcpy(&status, value.Data.data(), sizeof(status));
  return status <= CL_COMPLETE;
}

} // namespace gits::opencl
