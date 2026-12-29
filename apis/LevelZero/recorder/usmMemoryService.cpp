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
#include <string>
#include <thread>
#include <unordered_set>
#include <utility>

namespace gits::levelzero {

namespace {

uint64_t HashPage(const uint8_t* data, size_t size) {
  return XXH3_64bits(data, size);
}

// The hash of `size` zero bytes, at most a page.
uint64_t ZeroHash(size_t size) {
  static const uint8_t zeros[UsmMemoryService::PAGE_SIZE]{};
  return HashPage(zeros, size);
}

// The hash of a page whose bytes are not known, which no page is taken to have.
constexpr uint64_t UNKNOWN_HASH = 0;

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

// The hashes of the pages of the `size` bytes at `address`, one for each of `hashes`. Memory of
// at least PARALLEL_PAGES pages is hashed on all cores, which is faster than on one.
void HashPages(uint64_t address, size_t size, std::vector<uint64_t>& hashes) {
  constexpr size_t PARALLEL_PAGES = 1024;
  const uint8_t* bytes = Bytes(address);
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

constexpr size_t WORD = sizeof(uint64_t);

// The bytes of the page `page` of the allocation of `size` bytes at `address` with those of the
// 8-byte words, aligned in the address space, that they share with the pages next to it: the
// offsets of the first byte and of the end.
std::pair<size_t, size_t> PageWords(uint64_t address, size_t size, size_t page) {
  const size_t begin = page * UsmMemoryService::PAGE_SIZE;
  const size_t end = begin + PageBytes(size, page);
  const size_t before = std::min<size_t>((address + begin) % WORD, begin);
  const size_t after = (WORD - (address + end) % WORD) % WORD;
  return {begin - before, std::min(end + after, size)};
}

// Whether an 8-byte word, aligned in the address space, of the `size` bytes `data` at `address`
// is in one of `ranges`.
bool HoldsAddressIn(uint64_t address, const uint8_t* data, size_t size, const Ranges& ranges) {
  for (size_t word = (WORD - address % WORD) % WORD; word + WORD <= size; word += WORD) {
    uint64_t value{};
    std::memcpy(&value, data + word, sizeof(value));
    if (PointsInto(value, ranges)) {
      return true;
    }
  }
  return false;
}

// Appends the bytes of the `size` bytes `data` at `offset` in the allocation at `address`, which
// start and end at 8-byte words aligned in the address space or at the ends of the allocation,
// that differ from `copy`, and whole each word that differs and holds an address in either, or
// that holds an address of the memory allocated again, `reused` (see UsmMemoryService).
void AddChangedBytes(Regions& regions,
                     uint64_t address,
                     size_t offset,
                     const uint8_t* data,
                     const uint8_t* copy,
                     size_t size,
                     const std::function<bool(uint64_t)>& isAddress,
                     const Ranges& reused) {
  size_t bytes = 0;
  for (size_t word = 0; word < size; word += bytes) {
    bytes = std::min(WORD - (address + offset + word) % WORD, size - word);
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

// Adds the bytes from `begin` to `end` to `runs`, the end of each by its start, merged with the
// runs they touch.
void AddRun(std::map<uint64_t, uint64_t>& runs, uint64_t begin, uint64_t end) {
  auto it = runs.upper_bound(begin);
  if (it != runs.begin() && std::prev(it)->second >= begin) {
    --it;
  }
  while (it != runs.end() && it->first <= end) {
    begin = std::min(begin, it->first);
    end = std::max(end, it->second);
    it = runs.erase(it);
  }
  runs.emplace(begin, end);
}

// Removes the bytes from `begin` to `end` from `runs`.
void RemoveRun(std::map<uint64_t, uint64_t>& runs, uint64_t begin, uint64_t end) {
  auto it = runs.upper_bound(begin);
  if (it != runs.begin() && std::prev(it)->second > begin) {
    --it;
  }
  while (it != runs.end() && it->first < end) {
    const auto [from, to] = *it;
    it = runs.erase(it);
    if (from < begin) {
      runs.emplace(from, begin);
    }
    if (to > end) {
      runs.emplace(end, to);
      return;
    }
  }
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

// The lock of a service. The service calls no driver while it holds it. Unlocking releases the
// markers the service stopped holding meanwhile (m_Unreferenced).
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
    const std::vector<Marker> unreferenced = std::exchange(m_Service.m_Unreferenced, {});
    std::function<void(Marker)> release;
    if (!unreferenced.empty()) {
      release = m_Service.m_Driver.ReleaseMarker;
    }
    t_InService = false;
    m_Lock.unlock();
    if (release) {
      for (const Marker marker : unreferenced) {
        release(marker);
      }
    }
  }

  void Relock() {
    m_Lock.lock();
    t_InService = true;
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

void UsmMemoryService::SetCopyLimit(size_t limit) {
  const std::lock_guard lock(m_Mutex);
  m_CopyLimit = limit;
}

std::optional<std::string> UsmMemoryService::Failure() {
  const std::lock_guard lock(m_Mutex);
  CheckMissedFaultsLocked();
  return m_Failure;
}

bool UsmMemoryService::HasAllocations() const {
  return m_Count.load(std::memory_order_relaxed) != 0;
}

void UsmMemoryService::Allocated(uint64_t address, size_t size, bool shared) {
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
  m_Allocations[address] = std::move(allocation);
  m_Count.store(m_Allocations.size(), std::memory_order_relaxed);
}

void UsmMemoryService::PlainUsed(uint64_t address, size_t size) {
  const Lock lock(*this);
  const uint64_t end = address + size;
  auto it = m_Allocations.upper_bound(address);
  if (it != m_Allocations.begin() && address - std::prev(it)->first < std::prev(it)->second.Size) {
    --it;
  }
  std::vector<std::pair<uint64_t, size_t>> gaps;
  uint64_t covered = address;
  while (it != m_Allocations.end() && it->first < end) {
    if (it->second.Plain && !ReadableLocked(it->first, it->second)) {
      it = EraseLocked(it);
      continue;
    }
    if (it->first > covered) {
      gaps.emplace_back(covered, it->first - covered);
    }
    covered = std::max<uint64_t>(covered, it->first + it->second.Size);
    ++it;
  }
  if (covered < end) {
    gaps.emplace_back(covered, end - covered);
  }
  for (const auto& [start, bytes] : gaps) {
    Allocation fragment;
    fragment.Size = bytes;
    fragment.Plain = true;
    fragment.Id = ++m_LastId;
    fragment.Reused = m_ReusedBase + m_Reused.size();
    fragment.Hashes.assign(PageCount(bytes), UNKNOWN_HASH);
    m_Allocations[start] = std::move(fragment);
  }
  m_Count.store(m_Allocations.size(), std::memory_order_relaxed);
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

uint64_t UsmMemoryService::AllocationAt(uint64_t address) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Allocations.find(address);
  return it != m_Allocations.end() ? it->second.Id : 0;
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
  return FindLocked(address) != m_Allocations.end();
}

void UsmMemoryService::SetKernelArg(uint64_t kernel, uint32_t index, uint64_t value) {
  const std::lock_guard lock(m_Mutex);
  m_Kernels[kernel].Values[index] = value;
}

void UsmMemoryService::ClearKernelArg(uint64_t kernel, uint32_t index) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Kernels.find(kernel);
  if (it != m_Kernels.end()) {
    it->second.Values.erase(index);
  }
}

void UsmMemoryService::SetIndirectAccess(uint64_t kernel, bool host, bool shared) {
  const std::lock_guard lock(m_Mutex);
  auto& args = m_Kernels[kernel];
  args.IndirectHost = host;
  args.IndirectShared = shared;
}

void UsmMemoryService::RemoveKernel(uint64_t kernel) {
  const std::lock_guard lock(m_Mutex);
  m_Kernels.erase(kernel);
}

Reach UsmMemoryService::KernelReach(uint64_t kernel) {
  const std::lock_guard lock(m_Mutex);
  Reach reach;
  const auto it = m_Kernels.find(kernel);
  if (it == m_Kernels.end()) {
    return reach;
  }
  for (const auto& [index, value] : it->second.Values) {
    const auto allocation = FindLocked(value);
    if (allocation != m_Allocations.end() && !allocation->second.Plain) {
      reach.Addresses.push_back(value);
    }
  }
  reach.IndirectHost = it->second.IndirectHost;
  reach.IndirectShared = it->second.IndirectShared;
  return reach;
}

void UsmMemoryService::MadeResident(uint64_t address, size_t size) {
  const std::lock_guard lock(m_Mutex);
  const uint64_t end = address + size;
  auto it = m_Allocations.upper_bound(address);
  if (it != m_Allocations.begin() && address - std::prev(it)->first < std::prev(it)->second.Size) {
    --it;
  }
  for (; it != m_Allocations.end() && it->first < end; ++it) {
    if (!it->second.Plain && it->second.Size != 0) {
      AddRun(m_Resident, std::max(address, it->first), std::min(end, it->first + it->second.Size));
    }
  }
}

void UsmMemoryService::Evicted(uint64_t address, size_t size) {
  const std::lock_guard lock(m_Mutex);
  RemoveRun(m_Resident, address, address + size);
}

std::vector<UsmMemoryService::Update> UsmMemoryService::Capture(const Reach& reach) {
  Lock lock(*this);
  auto allocations = ReachLocked(reach);
  if (Poll(lock, PinLocked(allocations))) {
    allocations = ReachLocked(reach);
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

UsmMemoryService::Captured UsmMemoryService::Resolve(const Reach& reach) {
  Lock lock(*this);
  Captured captured;
  for (const auto allocation : ReachLocked(reach)) {
    captured.emplace_back(allocation->first, allocation->second.Id);
  }
  return captured;
}

bool UsmMemoryService::Written(const Reach& reach, Timeline timeline, bool supersedes, bool ended) {
  return Written(Resolve(reach), timeline, supersedes, ended);
}

bool UsmMemoryService::Written(const Captured& captured,
                               Timeline timeline,
                               bool supersedes,
                               bool ended) {
  Lock lock(*this);
  if (FindCapturedLocked(captured).empty()) {
    return true;
  }
  if (ended) {
    std::vector<std::pair<uint64_t, uint64_t>> stale;
    for (const auto allocation : FindCapturedLocked(captured)) {
      if (allocation->second.Pending.empty() &&
          ReadableLocked(allocation->first, allocation->second)) {
        allocation->second.Stale = true;
      }
      if (allocation->second.Stale) {
        stale.emplace_back(allocation->first, allocation->second.Id);
      }
    }
    Rehash(lock, stale);
    return true;
  }
  const auto addMarker = m_Driver.AddMarker;
  lock.Unlock();
  const Marker marker = addMarker ? addMarker(timeline) : nullptr;
  lock.Relock();
  if (marker == nullptr) {
    return false;
  }
  const auto allocations = FindCapturedLocked(captured);
  auto& held = m_Markers[marker];
  held.Uses += allocations.size();
  if (held.Uses == 0) {
    m_Markers.erase(marker);
    m_Unreferenced.push_back(marker);
    return true;
  }
  for (const auto allocation : allocations) {
    auto& pending = allocation->second.Pending;
    if (supersedes) {
      std::erase_if(pending, [&](const PendingCommand& command) {
        if (command.OnTimeline != timeline) {
          return false;
        }
        DropLocked(command.EndMarker);
        return true;
      });
    }
    pending.push_back({timeline, marker});
  }
  return true;
}

void UsmMemoryService::Waited() {
  Lock lock(*this);
  Poll(lock, PinAllLocked());
  CheckMissedFaultsLocked();
  // Those another thread reads too, which may not keep its read.
  std::vector<std::pair<uint64_t, uint64_t>> stale;
  for (auto& [address, allocation] : m_Allocations) {
    if (!allocation.Pending.empty() && !PollLocked(allocation) &&
        ReadableLocked(address, allocation)) {
      allocation.Stale = true;
    }
    if (allocation.Stale) {
      stale.emplace_back(address, allocation.Id);
    }
  }
  Rehash(lock, stale);
}

void UsmMemoryService::Rehash(Lock& lock, const std::vector<std::pair<uint64_t, uint64_t>>& stale) {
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
  const auto missed = [&](std::unique_ptr<uint8_t[]> copy, size_t size) {
    const std::lock_guard missedLock(m_MissedMutex);
    m_MissedFaults.push_back(address);
    if (copy) {
      m_MissedCopies.emplace_back(std::move(copy), size);
    }
    return false;
  };
  if (!TryLockBriefly(lock)) {
    return missed(nullptr, 0);
  }
  auto it = FindLocked(address);
  if (it == m_Allocations.end() || !it->second.Shared || !ReadableLocked(it->first, it->second)) {
    return false;
  }
  const uint64_t start = it->first;
  const size_t size = it->second.Size;
  const uint64_t id = it->second.Id;
  const uint64_t generation = it->second.Generation;
  std::unique_ptr<uint8_t[]> copy;
  if (size != 0) {
    copy = TakeCopyLocked(size);
  }
  lock.unlock();
  // All the pages: the driver made the whole allocation readable, and the device may have
  // written any of them. Other threads do not wait for the lock meanwhile.
  t_InService = true;
  std::vector<uint64_t> hashes(PageCount(size));
  if (copy) {
    CopyPages(Bytes(start), copy.get(), size, hashes);
  } else {
    HashPages(start, size, hashes);
  }
  t_InService = false;
  if (!TryLockBriefly(lock)) {
    return missed(std::move(copy), size);
  }
  it = m_Allocations.find(start);
  if (it == m_Allocations.end() || it->second.Id != id || it->second.Generation != generation) {
    KeepSpareLocked(std::move(copy), size);
    return false;
  }
  it->second.Hashes = std::move(hashes);
  if (copy) {
    KeepSpareLocked(std::exchange(it->second.Copy, std::move(copy)), size);
  }
  ++it->second.Generation;
  it->second.Stale = false;
  return true;
}

UsmMemoryService::Allocations::iterator UsmMemoryService::FindLocked(uint64_t address) {
  auto it = m_Allocations.upper_bound(address);
  if (it == m_Allocations.begin()) {
    return m_Allocations.end();
  }
  --it;
  return address - it->first < it->second.Size ? it : m_Allocations.end();
}

UsmMemoryService::Reached UsmMemoryService::ReachLocked(const Reach& reach) {
  Reached reached;
  if (m_Allocations.empty()) {
    return reached;
  }
  std::unordered_set<uint64_t> starts;
  auto add = [&](Allocations::iterator allocation) {
    if (allocation != m_Allocations.end() && starts.insert(allocation->first).second) {
      reached.push_back(allocation);
    }
  };
  for (const uint64_t address : reach.Addresses) {
    add(FindLocked(address));
  }
  const auto addRange = [&](uint64_t begin, uint64_t end) {
    auto it = m_Allocations.upper_bound(begin);
    if (it != m_Allocations.begin() && begin - std::prev(it)->first < std::prev(it)->second.Size) {
      --it;
    }
    for (; it != m_Allocations.end() && it->first < end; ++it) {
      add(it);
    }
  };
  for (const auto& [begin, end] : reach.Ranges) {
    addRange(begin, end);
  }
  if (reach.Resident) {
    for (const auto& [begin, end] : m_Resident) {
      addRange(begin, end);
    }
  }
  if (reach.IndirectHost || reach.IndirectShared) {
    for (auto it = m_Allocations.begin(); it != m_Allocations.end(); ++it) {
      if (!it->second.Plain && (it->second.Shared ? reach.IndirectShared : reach.IndirectHost)) {
        add(it);
      }
    }
  }
  return reached;
}

UsmMemoryService::Reached UsmMemoryService::FindCapturedLocked(const Captured& captured) {
  Reached reached;
  for (const auto& [address, id] : captured) {
    const auto it = m_Allocations.find(address);
    if (it != m_Allocations.end() && it->second.Id == id) {
      reached.push_back(it);
    }
  }
  return reached;
}

void UsmMemoryService::Read(
    Lock& lock, uint64_t address, uint64_t id, bool capture, std::vector<Update>& updates) {
  // Another thread keeps a read of the allocation in the meantime only as often as it reads it.
  constexpr size_t ATTEMPTS = 16;
  for (size_t attempt = 0; attempt < ATTEMPTS; ++attempt) {
    const auto it = m_Allocations.find(address);
    if (it == m_Allocations.end() || it->second.Id != id) {
      return;
    }
    Allocation& allocation = it->second;
    if (capture) {
      // Commands that ended without the application having waited for them: it cannot know
      // they ended, so it wrote nothing since.
      const bool hadPending = !allocation.Pending.empty();
      if (hadPending && PollLocked(allocation)) {
        return;
      }
      if (!ReadableLocked(address, allocation)) {
        if (allocation.Plain && !m_Failure) {
          m_Failure = "A command uses host memory the application did not allocate through Level "
                      "Zero that the host cannot read, so the Level Zero recorder cannot record "
                      "what the host wrote to it.";
        }
        return;
      }
      if (hadPending) {
        allocation.Stale = true;
      }
    } else if (!allocation.Stale || !ReadableLocked(address, allocation)) {
      return;
    }
    PageRead read;
    read.Address = address;
    read.Id = id;
    read.Generation = allocation.Generation;
    read.Size = allocation.Size;
    read.Rehash = allocation.Stale;
    read.Copied = allocation.Copy != nullptr;
    read.Hashes = allocation.Hashes;
    const uint64_t reused = m_ReusedBase + m_Reused.size();
    if (!read.Rehash && allocation.Reused < reused) {
      const size_t from = std::max(allocation.Reused, m_ReusedBase) - m_ReusedBase;
      read.Reused.assign(m_Reused.begin() + from, m_Reused.end());
      read.ReusedCount = reused;
    }
    if (read.Rehash && !read.Copied && read.Size != 0) {
      read.Copy = TakeCopyLocked(read.Size);
    }
    ReadPages(lock, read);
    if (KeepReadLocked(read, updates)) {
      return;
    }
  }
  if (!m_Failure) {
    m_Failure = "Other threads hashed host or shared memory again each time the Level Zero "
                "recorder read it, " +
                std::to_string(ATTEMPTS) +
                " times, so the recorder could not tell what the host wrote to it.";
  }
}

void UsmMemoryService::ReadPages(Lock& lock, PageRead& read) {
  lock.Unlock();
  t_InService = true;
  const uint8_t* bytes = Bytes(read.Address);
  if (read.Copy) {
    CopyPages(bytes, read.Copy.get(), read.Size, read.Hashes);
  } else if (read.Rehash && !read.Copied) {
    HashPages(read.Address, read.Size, read.Hashes);
  } else {
    std::vector<uint64_t> hashes(read.Hashes.size());
    HashPages(read.Address, read.Size, hashes);
    // A page with the bytes of the words it shares with the pages next to it, so that an
    // address across pages is recorded whole.
    uint8_t words[PAGE_SIZE + 2 * WORD];
    for (size_t index = 0; index < read.Hashes.size(); ++index) {
      const size_t offset = index * PAGE_SIZE;
      const size_t size = PageBytes(read.Size, index);
      const bool same = hashes[index] == read.Hashes[index];
      if (same && read.Reused.empty()) {
        continue;
      }
      // The hash and the bytes kept are the same, which the host may write meanwhile.
      const auto [begin, end] = PageWords(read.Address, read.Size, index);
      std::memcpy(words, bytes + begin, end - begin);
      if (same && !HoldsAddressIn(read.Address + begin, words, end - begin, read.Reused)) {
        continue;
      }
      read.Hashes[index] = HashPage(words + (offset - begin), size);
      if (read.Copied) {
        read.Changed.push_back(index);
        read.Bytes.insert(read.Bytes.end(), words, words + (end - begin));
        continue;
      }
      // Without the bytes of a word the region of the page before holds already.
      const auto& regions = read.Regions;
      size_t from = begin;
      if (!regions.empty()) {
        from = std::max<size_t>(begin, regions.back().Offset + regions.back().Data.size());
      }
      AddRegion(read.Regions, from, words + (from - begin), end - from);
    }
  }
  lock.Relock();
}

bool UsmMemoryService::KeepReadLocked(PageRead& read, std::vector<Update>& updates) {
  const auto it = m_Allocations.find(read.Address);
  if (it == m_Allocations.end() || it->second.Id != read.Id) {
    KeepSpareLocked(std::move(read.Copy), read.Size);
    return true;
  }
  Allocation& allocation = it->second;
  // A command given to a device or found ended meanwhile changes what the read is for.
  if (allocation.Generation != read.Generation || allocation.Stale != read.Rehash ||
      (!read.Rehash && !allocation.Pending.empty())) {
    KeepSpareLocked(std::move(read.Copy), read.Size);
    return false;
  }
  if (read.Rehash) {
    ++allocation.Generation;
    allocation.Stale = false;
    allocation.Hashes = std::move(read.Hashes);
    if (read.Copy) {
      KeepSpareLocked(std::exchange(allocation.Copy, std::move(read.Copy)), read.Size);
    } else if (allocation.Copy) {
      size_t at = 0;
      for (const size_t index : read.Changed) {
        const auto [begin, end] = PageWords(read.Address, read.Size, index);
        const size_t offset = index * PAGE_SIZE;
        std::memcpy(allocation.Copy.get() + offset, read.Bytes.data() + at + (offset - begin),
                    PageBytes(read.Size, index));
        at += end - begin;
      }
    }
    return true;
  }
  Update update;
  update.Address = read.Address;
  if (allocation.Copy) {
    size_t at = 0;
    // The end of the words compared, which the next page may share.
    size_t compared = 0;
    for (const size_t index : read.Changed) {
      const auto [begin, end] = PageWords(read.Address, read.Size, index);
      const uint8_t* written = read.Bytes.data() + at;
      at += end - begin;
      const size_t from = std::max(begin, compared);
      AddChangedBytes(update.Regions, read.Address, from, written + (from - begin),
                      allocation.Copy.get() + from, end - from, m_Driver.IsAddress, read.Reused);
      compared = end;
      // Only the bytes of the page, whose hash they are.
      const size_t offset = index * PAGE_SIZE;
      std::memcpy(allocation.Copy.get() + offset, written + (offset - begin),
                  PageBytes(read.Size, index));
    }
  } else {
    update.Regions = std::move(read.Regions);
  }
  if (!read.Changed.empty() || !update.Regions.empty()) {
    ++allocation.Generation;
  }
  allocation.Reused = std::max(allocation.Reused, read.ReusedCount);
  allocation.Hashes = std::move(read.Hashes);
  if (!update.Regions.empty()) {
    if (m_Driver.CreateCommandKey) {
      update.Key = m_Driver.CreateCommandKey();
    }
    updates.push_back(std::move(update));
  }
  return true;
}

std::vector<Marker> UsmMemoryService::PinLocked(const Reached& allocations) {
  std::vector<Marker> pinned;
  for (const auto allocation : allocations) {
    for (const auto& pending : allocation->second.Pending) {
      const auto held = m_Markers.find(pending.EndMarker);
      if (held != m_Markers.end() && !held->second.Ended &&
          std::find(pinned.begin(), pinned.end(), pending.EndMarker) == pinned.end()) {
        ++held->second.Uses;
        pinned.push_back(pending.EndMarker);
      }
    }
  }
  return pinned;
}

std::vector<Marker> UsmMemoryService::PinAllLocked() {
  std::vector<Marker> pinned;
  for (auto& [marker, held] : m_Markers) {
    if (!held.Ended) {
      ++held.Uses;
      pinned.push_back(marker);
    }
  }
  return pinned;
}

bool UsmMemoryService::Poll(Lock& lock, const std::vector<Marker>& pinned) {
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
    const auto held = m_Markers.find(pinned[i]);
    if (held != m_Markers.end() && ends[i] != 0) {
      held->second.Ended = true;
    }
    DropLocked(pinned[i]);
  }
  return true;
}

bool UsmMemoryService::PollLocked(Allocation& allocation) {
  std::erase_if(allocation.Pending, [&](const PendingCommand& command) {
    const auto held = m_Markers.find(command.EndMarker);
    if (held != m_Markers.end() && !held->second.Ended) {
      return false;
    }
    DropLocked(command.EndMarker);
    return true;
  });
  return !allocation.Pending.empty();
}

void UsmMemoryService::DropLocked(Marker marker) {
  const auto held = m_Markers.find(marker);
  if (held == m_Markers.end() || --held->second.Uses != 0) {
    return;
  }
  m_Markers.erase(held);
  m_Unreferenced.push_back(marker);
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
    m_Failure = "The Level Zero recorder has no memory for a copy of " + std::to_string(size) +
                " bytes of host or shared memory a device may have written, by which it tells "
                "what the host wrote to the memory. Record the stream on a system with more "
                "memory.";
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
    m_Failure = "Copies of host and shared memory, which tell what the host wrote to it from "
                "what a device wrote, would take more than the " +
                std::to_string(m_CopyLimit >> 20) +
                " MiB the Level Zero recorder keeps them to. Record the stream on a system with "
                "more memory.";
  }
  return false;
}

void UsmMemoryService::CheckMissedFaultsLocked() {
  std::vector<uint64_t> missed;
  std::vector<std::pair<std::unique_ptr<uint8_t[]>, size_t>> copies;
  {
    const std::lock_guard missedLock(m_MissedMutex);
    missed.swap(m_MissedFaults);
    copies.swap(m_MissedCopies);
  }
  for (auto& [copy, size] : copies) {
    KeepSpareLocked(std::move(copy), size);
  }
  for (const uint64_t address : missed) {
    const auto it = FindLocked(address);
    if (it != m_Allocations.end() && it->second.Shared && !m_Failure) {
      m_Failure = "The host touched shared memory that a device may have written while another "
                  "thread kept the Level Zero recorder busy, so the recorder could not copy it "
                  "first and cannot tell what the host wrote to it from what the device wrote.";
    }
  }
}

UsmMemoryService::Allocations::iterator UsmMemoryService::EraseLocked(
    Allocations::iterator allocation) {
  for (const auto& pending : allocation->second.Pending) {
    DropLocked(pending.EndMarker);
  }
  if (allocation->second.Copy) {
    m_CopyBytes -= allocation->second.Size;
  }
  // The spare copy is most likely one of the allocation.
  if (m_SpareSize != 0 && m_SpareSize == allocation->second.Size) {
    m_CopyBytes -= m_SpareSize;
    m_Spare.reset();
    m_SpareSize = 0;
  }
  RemoveRun(m_Resident, allocation->first, allocation->first + allocation->second.Size);
  const auto next = m_Allocations.erase(allocation);
  m_Count.store(m_Allocations.size(), std::memory_order_relaxed);
  return next;
}

} // namespace gits::levelzero
