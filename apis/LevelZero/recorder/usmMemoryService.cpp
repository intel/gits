// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "usmMemoryService.h"

#include <windows.h>
#include <xxhash.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <execution>
#include <iterator>
#include <memory>
#include <new>
#include <span>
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

// Runs `body` with `context`. Returns false if it faulted reading memory, as it does when the
// application frees memory that is being read; no object may need destruction here, as /EHsc
// runs no destructors for structured exceptions.
bool RunWithoutFault(void (*body)(void*), void* context) {
  __try {
    body(context);
    return true;
  } __except (GetExceptionCode() == EXCEPTION_ACCESS_VIOLATION ||
                      GetExceptionCode() == EXCEPTION_IN_PAGE_ERROR
                  ? EXCEPTION_EXECUTE_HANDLER
                  : EXCEPTION_CONTINUE_SEARCH) {
    return false;
  }
}

// Runs `body`, a callable without arguments, as RunWithoutFault does.
template <typename Body>
bool RunGuarded(Body& body) {
  return RunWithoutFault([](void* context) { (*static_cast<Body*>(context))(); }, &body);
}

// The hashes of the pages of the `size` bytes `bytes`, one for each of `hashes`. Memory of at
// least PARALLEL_PAGES pages is hashed on all cores, which is faster than on one. Returns false
// if reading the memory faulted: each core guards its own reads, as a fault on a thread that
// does not is one of the process.
bool HashPages(const uint8_t* bytes, size_t size, std::vector<uint64_t>& hashes) {
  constexpr size_t PARALLEL_PAGES = 1024;
  const auto hash = [&](uint64_t& each) {
    const size_t page = &each - hashes.data();
    each = HashPage(bytes + page * UsmMemoryService::PAGE_SIZE, PageBytes(size, page));
  };
  if (hashes.size() < PARALLEL_PAGES) {
    auto hashAll = [&] { std::for_each(hashes.begin(), hashes.end(), hash); };
    return RunGuarded(hashAll);
  }
  std::atomic<bool> faulted = false;
  std::for_each(std::execution::par, hashes.begin(), hashes.end(), [&](uint64_t& each) {
    if (faulted.load(std::memory_order_relaxed)) {
      return;
    }
    // A fault of the read is one of the service on every thread that reads (see Faulted).
    const bool inService = std::exchange(t_InService, true);
    auto hashOne = [&] { hash(each); };
    if (!RunGuarded(hashOne)) {
      faulted.store(true, std::memory_order_relaxed);
    }
    t_InService = inService;
  });
  return !faulted.load(std::memory_order_relaxed);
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

// CopyPages of memory the application may free meanwhile. Returns false if reading it faulted.
bool CopyPagesFromApplication(const uint8_t* source,
                              uint8_t* copy,
                              size_t size,
                              std::vector<uint64_t>& hashes) {
  auto copyAll = [&] { CopyPages(source, copy, size, hashes); };
  return RunGuarded(copyAll);
}

// `size` bytes of memory for a copy, not initialized, or null if there is no such memory.
std::unique_ptr<uint8_t[]> NewCopy(size_t size) {
  try {
    return std::make_unique_for_overwrite<uint8_t[]>(size);
  } catch (const std::bad_alloc&) {
    return nullptr;
  }
}

using Update = UsmMemoryService::Update;

// Appends the `size` bytes `data` at `offset` to `update`, merged into the last region if it
// ends there.
void AddRegion(Update& update, size_t offset, const uint8_t* data, size_t size) {
  auto& regions = update.Regions;
  if (!regions.empty() && regions.back().Offset + regions.back().Size == offset) {
    regions.back().Size += size;
  } else {
    regions.push_back({offset, size});
  }
  update.Data.insert(update.Data.end(), data, data + size);
}

// Appends `update` to `updates` with a key from `createKey`, unless it has no regions.
void AddUpdate(Update& update,
               const std::function<uint64_t()>& createKey,
               std::vector<Update>& updates) {
  if (update.Regions.empty()) {
    return;
  }
  if (createKey) {
    update.Key = createKey();
  }
  updates.push_back(std::move(update));
}

using Ranges = std::vector<std::pair<uint64_t, uint64_t>>;

// Whether `value` is in one of `ranges` or at its end.
bool PointsInto(uint64_t value, std::span<const Ranges::value_type> ranges) {
  return std::any_of(ranges.begin(), ranges.end(), [&](const auto& range) {
    return value - range.first <= range.second - range.first;
  });
}

constexpr size_t WORD = sizeof(uint64_t);

// The start of the aligned word that holds `address`.
uint64_t WordStart(uint64_t address) {
  return address - address % WORD;
}

// The incomplete aligned words at the ends of a fragment, each at most once.
template <typename Visit>
void FragmentEdges(uint64_t address, size_t size, Visit visit) {
  const size_t first = std::min<size_t>((WORD - address % WORD) % WORD, size);
  if (first != 0) {
    visit(0, first);
  }
  const size_t last = (address + size) % WORD;
  if (last != 0 && first < size) {
    visit(size - last, last);
  }
}

// A complete word will replace these bytes at the end or start of a fragment's update.
void RemoveWordBytes(Update& update, uint64_t word) {
  auto& regions = update.Regions;
  if (update.Address <= word) {
    const size_t offset = word - update.Address;
    while (!regions.empty() && regions.back().Offset + regions.back().Size > offset) {
      auto& last = regions.back();
      const size_t keep = offset > last.Offset ? offset - last.Offset : 0;
      update.Data.resize(update.Data.size() - (last.Size - keep));
      if (keep != 0) {
        last.Size = keep;
        break;
      }
      regions.pop_back();
    }
  } else {
    const size_t end = word + WORD - update.Address;
    size_t remove = 0;
    auto it = regions.begin();
    while (it != regions.end() && it->Offset < end) {
      const size_t bytes = std::min<size_t>(it->Size, end - it->Offset);
      remove += bytes;
      it->Offset += bytes;
      it->Size -= bytes;
      if (it->Size != 0) {
        break;
      }
      ++it;
    }
    regions.erase(regions.begin(), it);
    update.Data.erase(update.Data.begin(), update.Data.begin() + remove);
  }
}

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
void AddChangedBytes(Update& update,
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
        AddRegion(update, offset + word, data + word, WORD);
        continue;
      }
    }
    if (same) {
      continue;
    }
    for (size_t byte = word; byte < word + bytes; ++byte) {
      if (data[byte] != copy[byte]) {
        AddRegion(update, offset + byte, data + byte, 1);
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

  // Waits for `condition` without the lock, or for 1 ms.
  void WaitFor(std::condition_variable& condition) {
    condition.wait_for(m_Lock, std::chrono::milliseconds(1));
  }

  void Wait(std::condition_variable& condition) {
    condition.wait(m_Lock);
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

void UsmMemoryService::Allocated(uint64_t address, size_t size, bool shared, bool holdsData) {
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
  allocation.Reused = ReusedCountLocked();
  const size_t pages = PageCount(size);
  allocation.Hashes.assign(pages, ZeroHash(PAGE_SIZE));
  if (pages != 0 && size % PAGE_SIZE != 0) {
    allocation.Hashes.back() = ZeroHash(size % PAGE_SIZE);
  }
  if (holdsData && pages != 0) {
    // The bytes are as they are, the player does not clear them.
    if (!HashPages(Bytes(address), size, allocation.Hashes)) {
      FailLocked("The Level Zero recorder could not read host or shared memory the "
                 "application allocated from imported memory.");
    }
  }
  m_Allocations[address] = std::move(allocation);
  m_Count.store(m_Allocations.size(), std::memory_order_relaxed);
}

bool UsmMemoryService::SplitPlainLocked(Allocations::iterator fragment,
                                        uint64_t begin,
                                        uint64_t end) {
  const auto& original = fragment->second;
  const uint64_t base = fragment->first;
  const uint64_t last = base + original.Size;
  Allocations pieces;
  uint64_t from = base;
  for (const uint64_t to : {std::max(base, begin), std::min(last, end), last}) {
    if (from == to) {
      continue;
    }
    auto& piece = pieces[from];
    piece.Size = to - from;
    piece.Id = ++m_LastId;
    piece.Plain = true;
    piece.Stale = original.Stale;
    piece.Reused = original.Reused;
    piece.Hashes.resize(PageCount(piece.Size), UNKNOWN_HASH);
    const size_t offset = from - base;
    if (original.Copy) {
      // The host may already have changed the live bytes since the device finished.
      piece.Copy = NewCopy(piece.Size);
      if (!piece.Copy) {
        NoMemoryLocked(piece.Size);
        return false;
      }
      CopyPages(original.Copy.get() + offset, piece.Copy.get(), piece.Size, piece.Hashes);
    } else if (offset % PAGE_SIZE == 0) {
      // Without saved bytes only hashes of identical page ranges can be kept.
      const size_t first = offset / PAGE_SIZE;
      for (size_t i = 0; i < piece.Hashes.size(); ++i) {
        if (PageBytes(piece.Size, i) == PageBytes(original.Size, first + i)) {
          piece.Hashes[i] = original.Hashes[first + i];
        }
      }
    }
    from = to;
  }
  // The pieces replace exactly the bytes already counted in m_CopyBytes.
  m_Allocations.erase(fragment);
  m_Allocations.merge(pieces);
  return true;
}

void UsmMemoryService::PlainUsed(uint64_t address, size_t size) {
  if (size == 0) {
    return;
  }
  const Lock lock(*this);
  const uint64_t end = address + size;
  auto it = FirstOverlappingLocked(address);
  std::vector<std::pair<uint64_t, size_t>> fragments;
  uint64_t covered = address;
  while (it != m_Allocations.end() && it->first < end) {
    Allocation& allocation = it->second;
    if (allocation.Plain && !ReadableLocked(it->first, allocation)) {
      it = EraseLocked(it);
      continue;
    }
    const uint64_t last = it->first + allocation.Size;
    if (it->first > covered) {
      fragments.emplace_back(covered, it->first - covered);
    }
    covered = std::max<uint64_t>(covered, last);
    const auto current = it++;
    if (allocation.Plain && (current->first < address || last > end) &&
        allocation.Pending.empty() && allocation.Readers == 0 && allocation.Reservations.empty() &&
        allocation.Resolved == 0 && !allocation.Freeing) {
      if (!SplitPlainLocked(current, address, end)) {
        return;
      }
    }
  }
  if (covered < end) {
    fragments.emplace_back(covered, end - covered);
  }
  for (const auto& [start, bytes] : fragments) {
    Allocation fragment;
    fragment.Size = bytes;
    fragment.Plain = true;
    fragment.Id = ++m_LastId;
    fragment.Reused = ReusedCountLocked();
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

uint64_t UsmMemoryService::Freeing(uint64_t address) {
  Lock lock(*this);
  for (;;) {
    CheckMissedFaultsLocked();
    const auto it = m_Allocations.find(address);
    if (it == m_Allocations.end()) {
      return 0;
    }
    it->second.Freeing = true;
    if (it->second.Readers == 0) {
      return it->second.Id;
    }
    lock.WaitFor(m_ReadsEnded);
  }
}

void UsmMemoryService::NotFreed(uint64_t address, uint64_t id) {
  const Lock lock(*this);
  const auto it = FindIdLocked(address, id);
  if (it != m_Allocations.end()) {
    it->second.Freeing = false;
  }
}

void UsmMemoryService::Freed(uint64_t address, uint64_t id) {
  const Lock lock(*this);
  const auto it = FindIdLocked(address, id);
  if (it != m_Allocations.end()) {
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
  auto it = FirstOverlappingLocked(address);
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
  SplitWords words;
  for (const auto& [address, id] : reached) {
    Read(lock, address, id, &words, updates);
  }
  FinishSplitWordsLocked(words, updates);
  return updates;
}

UsmMemoryService::Captured UsmMemoryService::Resolve(const Reach& reach,
                                                     const std::map<uint64_t, Reach>& eventWrites,
                                                     const EventCovers& covers) {
  Lock lock(*this);
  Captured captured;
  captured.Covers = covers;
  for (const auto allocation : ReachLocked(reach)) {
    captured.Allocations.push_back({allocation->first, allocation->second.Id});
  }
  for (const auto& [event, writes] : eventWrites) {
    for (const auto allocation : ReachLocked(writes)) {
      captured.Allocations.push_back({allocation->first, allocation->second.Id, event});
    }
  }
  for (const auto& [address, id, event] : captured.Allocations) {
    ++FindIdLocked(address, id)->second.Resolved;
  }
  captured.Pinned = !captured.Allocations.empty();
  return captured;
}

void UsmMemoryService::Reserve(Captured& captured, uint64_t signal) {
  if (captured.Allocations.empty()) {
    return;
  }
  Lock lock(*this);
  captured.Submission = ++m_LastSubmission;
  auto bind = [&](uint64_t handle, bool partial) {
    ForgetSignalLocked(handle);
    m_Signals.emplace(handle, SignalState{captured.Submission, partial});
    captured.Signals.push_back(handle);
  };
  const bool pinned = captured.Pinned;
  captured.Pinned = false;
  uint64_t lastEvent = 0;
  for (const auto& [address, id, event] : captured.Allocations) {
    const auto it = FindIdLocked(address, id);
    if (it == m_Allocations.end()) {
      continue;
    }
    it->second.Reservations.push_back({captured.Submission, event});
    if (pinned) {
      UnpinLocked(it);
    }
    // Resolve groups the allocations by event.
    if (event != 0 && event != lastEvent) {
      bind(event, true);
      lastEvent = event;
    }
  }
  for (const auto& [event, covered] : captured.Covers) {
    const auto ends = [&](uint64_t other) {
      return std::any_of(
          captured.Allocations.begin(), captured.Allocations.end(),
          [&](const CapturedAllocation& allocation) { return allocation.Event == other; });
    };
    if (!ends(event) && std::none_of(covered.begin(), covered.end(), ends)) {
      continue;
    }
    if (const auto it = m_Signals.find(event);
        it == m_Signals.end() || it->second.Submission != captured.Submission) {
      bind(event, true);
    }
    m_Signals.at(event).Covers = covered;
  }
  if (signal != 0) {
    bind(signal, false);
  }
  for (;;) {
    CheckMissedFaultsLocked();
    const auto allocations = FindCapturedLocked(captured);
    if (std::none_of(allocations.begin(), allocations.end(),
                     [](const auto allocation) { return allocation->second.Readers != 0; })) {
      return;
    }
    lock.WaitFor(m_ReadsEnded);
  }
}

void UsmMemoryService::Submitting(const Captured& captured, UsmScope scope) {
  if (captured.Submission != 0) {
    const std::lock_guard lock(m_Mutex);
    m_InFlight.emplace(captured.Submission, UsmWait{scope, ++m_LastStarted});
  }
}

UsmWait UsmMemoryService::BeforeWait(UsmScope scope) {
  const std::lock_guard lock(m_Mutex);
  return {scope, m_LastStarted};
}

void UsmMemoryService::Unresolve(Captured& captured) {
  const std::lock_guard lock(m_Mutex);
  if (!captured.Pinned) {
    return;
  }
  captured.Pinned = false;
  for (const auto& [address, id, event] : captured.Allocations) {
    if (const auto it = FindIdLocked(address, id); it != m_Allocations.end()) {
      UnpinLocked(it);
    }
  }
}

void UsmMemoryService::UnpinLocked(Allocations::iterator allocation) {
  if (allocation->second.Resolved != 0) {
    --allocation->second.Resolved;
  }
}

void UsmMemoryService::Unreserve(Captured& captured) {
  Unresolve(captured);
  if (captured.Submission == 0) {
    return;
  }
  Lock lock(*this);
  UnreserveLocked(captured, FindCapturedLocked(captured));
}

bool UsmMemoryService::Written(
    const Reach& reach, Timeline timeline, bool supersedes, bool ended, uint64_t signal) {
  Captured captured = Resolve(reach);
  Reserve(captured, signal);
  return Written(captured, timeline, supersedes, ended);
}

bool UsmMemoryService::Written(Captured& captured, Timeline timeline, bool supersedes, bool ended) {
  Lock lock(*this);
  auto allocations = FindCapturedLocked(captured);
  if (allocations.empty()) {
    UnreserveLocked(captured, allocations);
    return true;
  }
  if (ended) {
    // The synchronous work may itself have waited on an earlier asynchronous writer.
    // Keep our reservation while polling and recheck identities after unlocking.
    if (Poll(lock, PinLocked(allocations))) {
      allocations = FindCapturedLocked(captured);
    }
    UnreserveLocked(captured, allocations);
    std::vector<std::pair<uint64_t, uint64_t>> stale;
    for (const auto allocation : allocations) {
      if (!PollLocked(allocation->second)) {
        allocation->second.Stale = true;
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
  allocations = FindCapturedLocked(captured);
  UnreserveLocked(captured, allocations, marker, timeline, supersedes);
  if (marker == nullptr) {
    return allocations.empty();
  }
  if (allocations.empty()) {
    m_Unreferenced.push_back(marker);
  }
  return true;
}

void UsmMemoryService::CompleteEventLocked(uint64_t submission, uint64_t event) {
  // The submitter may still be in a synchronous driver call waiting for the host to
  // unblock later commands. Retire only this append, even before marker publication.
  const auto matches = [&](const Writer& writer) {
    return writer.Submission == submission && writer.Event == event;
  };
  for (auto& [address, allocation] : m_Allocations) {
    const auto reserved = std::erase_if(allocation.Reservations, matches);
    const auto pending = std::erase_if(allocation.Pending, [&](const PendingCommand& command) {
      if (!matches(command.Source)) {
        return false;
      }
      DropLocked(command.EndMarker);
      return true;
    });
    if ((reserved || pending) && allocation.Pending.empty() && allocation.Reservations.empty()) {
      allocation.Stale = true;
    }
  }
}

void UsmMemoryService::Waited(uint64_t signal, UsmWait wait) {
  Lock lock(*this);
  if (wait.Through != 0) {
    while (std::any_of(m_InFlight.begin(), m_InFlight.end(),
                       [&](const auto& entry) { return wait.Covers(entry.second); })) {
      lock.Wait(m_SubmissionFinished);
    }
    // A marker added after the driver's wait need not itself have completed yet.
    for (auto& [marker, held] : m_Markers) {
      if (wait.Covers(held.Submitted)) {
        held.Covered = true;
      }
    }
  }
  if (auto it = m_Signals.find(signal); it != m_Signals.end()) {
    // The driver can finish the work before the submitting wrapper publishes its marker.
    // Never wait for, or cover, a later use of the same event or fence.
    const uint64_t submission = it->second.Submission;
    while (it != m_Signals.end() && it->second.Submission == submission) {
      if (it->second.Partial) {
        const std::vector<uint64_t> covered = it->second.Covers;
        CompleteEventLocked(submission, signal);
        ForgetSignalLocked(signal);
        for (const uint64_t other : covered) {
          CompleteEventLocked(submission, other);
          if (const auto state = m_Signals.find(other);
              state != m_Signals.end() && state->second.Submission == submission) {
            ForgetSignalLocked(other);
          }
        }
        break;
      }
      if (it->second.EndMarker != nullptr) {
        m_Markers.at(it->second.EndMarker).Covered = true;
        break;
      }
      lock.Wait(m_SubmissionFinished);
      it = m_Signals.find(signal);
    }
  }
  // A single marker can stand for a fence and several append events.
  std::erase_if(m_Signals, [&](const auto& entry) {
    const auto marker = entry.second.EndMarker;
    if (!marker || !m_Markers.at(marker).Covered) {
      return false;
    }
    DropLocked(marker);
    return true;
  });
  Poll(lock, PinAllLocked());
  CheckMissedFaultsLocked();
  // Those another thread reads too, which may not keep its read.
  std::vector<std::pair<uint64_t, uint64_t>> stale;
  for (auto& [address, allocation] : m_Allocations) {
    if (!allocation.Pending.empty() && !PollLocked(allocation)) {
      allocation.Stale = true;
    }
    if (allocation.Stale) {
      stale.emplace_back(address, allocation.Id);
    }
  }
  Rehash(lock, stale);
}

void UsmMemoryService::SignalReset(uint64_t signal) {
  Lock lock(*this);
  ForgetSignalLocked(signal);
}

void UsmMemoryService::Rehash(Lock& lock, const std::vector<std::pair<uint64_t, uint64_t>>& stale) {
  std::vector<Update> none;
  for (const auto& [address, id] : stale) {
    Read(lock, address, id, nullptr, none);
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
  if (it == m_Allocations.end() || !it->second.Shared || !ReadableLocked(it->first, it->second)) {
    return false;
  }
  // No device may have written the memory since it was hashed, so what changed the host wrote.
  if (!it->second.Stale && it->second.Pending.empty()) {
    it->second.Sealed = false;
    ++it->second.Generation;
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
  ++it->second.Readers;
  lock.unlock();
  // All the pages: the driver made the whole allocation readable, and the device may have
  // written any of them. Other threads do not wait for the lock meanwhile.
  t_InService = true;
  std::vector<uint64_t> hashes(PageCount(size));
  const bool read = copy ? CopyPagesFromApplication(Bytes(start), copy.get(), size, hashes)
                         : HashPages(Bytes(start), size, hashes);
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
  it = FindIdLocked(start, id);
  // The application freed memory the read reached, or the driver made it unreadable: the pages
  // keep their hashes, so the next update holds what the device wrote as well.
  if (!read || it == m_Allocations.end() || it->second.Generation != generation) {
    KeepSpareLocked(std::move(copy), size);
    return false;
  }
  it->second.Hashes = std::move(hashes);
  if (copy) {
    KeepSpareLocked(std::exchange(it->second.Copy, std::move(copy)), size);
  }
  ++it->second.Generation;
  it->second.Stale = false;
  it->second.Sealed = false;
  return true;
}

void UsmMemoryService::EndReadLocked(uint64_t address, uint64_t id) {
  const auto it = FindIdLocked(address, id);
  if (it != m_Allocations.end() && it->second.Readers != 0 && --it->second.Readers == 0) {
    m_ReadsEnded.notify_all();
  }
}

void UsmMemoryService::UnreserveLocked(Captured& captured,
                                       const Reached& allocations,
                                       Marker marker,
                                       Timeline timeline,
                                       bool supersedes) {
  // Disarm the wrapper guard before any further driver calls or host reads can fault.
  const uint64_t submission = std::exchange(captured.Submission, 0);
  const auto started = m_InFlight.find(submission);
  const bool publish = marker != nullptr && !allocations.empty();
  if (started != m_InFlight.end()) {
    if (publish) {
      m_Markers[marker].Submitted = started->second;
    }
    m_InFlight.erase(started);
  }
  for (const auto allocation : allocations) {
    auto& pending = allocation->second.Pending;
    if (publish && supersedes) {
      std::erase_if(pending, [&](const PendingCommand& command) {
        if (command.OnTimeline != timeline || command.Source.Submission >= submission) {
          return false;
        }
        DropLocked(command.EndMarker);
        return true;
      });
    }
    std::erase_if(allocation->second.Reservations, [&](const Writer& writer) {
      if (writer.Submission != submission) {
        return false;
      }
      if (publish) {
        pending.push_back({timeline, marker, writer});
        ++m_Markers[marker].Uses;
      }
      return true;
    });
  }
  for (const auto signal : captured.Signals) {
    const auto it = m_Signals.find(signal);
    if (it == m_Signals.end() || it->second.Submission != submission) {
      continue;
    }
    if (publish) {
      ++m_Markers[marker].Uses;
      it->second.EndMarker = marker;
    } else {
      m_Signals.erase(it);
    }
  }
  captured.Signals.clear();
  m_SubmissionFinished.notify_all();
}

UsmMemoryService::Allocations::iterator UsmMemoryService::FirstOverlappingLocked(uint64_t address) {
  auto it = m_Allocations.upper_bound(address);
  if (it != m_Allocations.begin() && address - std::prev(it)->first < std::prev(it)->second.Size) {
    --it;
  }
  return it;
}

UsmMemoryService::Allocations::iterator UsmMemoryService::FindIdLocked(uint64_t address,
                                                                       uint64_t id) {
  const auto it = m_Allocations.find(address);
  return it != m_Allocations.end() && it->second.Id == id ? it : m_Allocations.end();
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
    for (auto it = FirstOverlappingLocked(begin); it != m_Allocations.end() && it->first < end;
         ++it) {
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
  std::unordered_set<uint64_t> seen;
  const bool grouped = !captured.Allocations.empty() && captured.Allocations.back().Event != 0;
  for (const auto& [address, id, event] : captured.Allocations) {
    const auto it = FindIdLocked(address, id);
    if (it == m_Allocations.end() || (grouped && !seen.insert(id).second)) {
      continue;
    }
    const auto& reservations = it->second.Reservations;
    if (std::any_of(reservations.begin(), reservations.end(), [&](const Writer& writer) {
          return writer.Submission == captured.Submission;
        })) {
      reached.push_back(it);
    }
  }
  return reached;
}

void UsmMemoryService::Read(
    Lock& lock, uint64_t address, uint64_t id, SplitWords* words, std::vector<Update>& updates) {
  // Another thread keeps a read of the allocation in the meantime only as often as it reads it.
  constexpr size_t ATTEMPTS = 16;
  for (size_t attempt = 0; attempt < ATTEMPTS; ++attempt) {
    const auto it = FindIdLocked(address, id);
    if (it == m_Allocations.end()) {
      return;
    }
    Allocation& allocation = it->second;
    if (!allocation.Reservations.empty() || allocation.Freeing) {
      return;
    }
    bool throughDevice = false;
    if (words) {
      // Commands that ended without the application having waited for them: it cannot know
      // they ended, so it wrote nothing since.
      if (!allocation.Pending.empty()) {
        if (PollLocked(allocation)) {
          return;
        }
        allocation.Stale = true;
      }
      if (!ReadableLocked(address, allocation)) {
        if (allocation.Plain) {
          FailLocked("A command uses host memory the application did not allocate through "
                     "Level Zero that the host cannot read, so the Level Zero recorder cannot "
                     "record what the host wrote to it.");
          return;
        }
        // A read from the host would move protected memory back from the device.
        if (allocation.Stale || allocation.Sealed || !m_Driver.ReadThroughDevice) {
          return;
        }
        throughDevice = true;
      }
    } else if (!allocation.Stale || !allocation.Pending.empty() ||
               !ReadableLocked(address, allocation)) {
      return;
    }
    PageRead read;
    read.Address = address;
    read.Id = id;
    read.Generation = allocation.Generation;
    read.Size = allocation.Size;
    read.Rehash = allocation.Stale;
    read.Copied = allocation.Copy != nullptr;
    read.SplitEdges = allocation.Plain && !read.Rehash && m_Driver.IsAddress &&
                      (address % WORD != 0 || (address + read.Size) % WORD != 0);
    read.ThroughDevice = throughDevice;
    if (throughDevice) {
      read.ReadThroughDevice = m_Driver.ReadThroughDevice;
    }
    ++allocation.Readers;
    read.Hashes = allocation.Hashes;
    const uint64_t reused = ReusedCountLocked();
    if (!read.Rehash && allocation.Reused < reused) {
      const size_t from = std::max(allocation.Reused, m_ReusedBase) - m_ReusedBase;
      read.Reused.assign(m_Reused.begin() + from, m_Reused.end());
      read.ReusedCount = reused;
    }
    if (read.Rehash && !read.Copied && read.Size != 0) {
      read.Copy = TakeCopyLocked(read.Size);
    }
    ReadPages(lock, read);
    EndReadLocked(address, id);
    if (read.Interrupted) {
      FailLocked("The Level Zero recorder could not read host or shared memory, which the "
                 "application may have freed or the driver may have made unreadable, so it "
                 "cannot tell what the host wrote to the memory.");
      return;
    }
    if (read.Failed) {
      FailLocked("The Level Zero recorder could not copy shared memory the driver moved to a "
                 "device back through the device, so it cannot record what the host wrote to "
                 "the memory before.");
      return;
    }
    if (KeepReadLocked(read, words, updates)) {
      return;
    }
  }
  FailLocked("Other threads hashed host or shared memory again each time the Level Zero "
             "recorder read it, " +
             std::to_string(ATTEMPTS) +
             " times, so the recorder could not tell what the host wrote to it.");
}

// Reads the pages of `read`, without the lock.
void UsmMemoryService::ReadPageBytes(PageRead& read) {
  const uint8_t* bytes = Bytes(read.Address);
  std::unique_ptr<uint8_t[]> staged;
  if (read.ThroughDevice) {
    staged = NewCopy(read.Size);
    if (!staged || !read.ReadThroughDevice(read.Address, staged.get(), read.Size)) {
      read.Failed = true;
      return;
    }
    bytes = staged.get();
  }
  if (read.Copy) {
    read.Interrupted = !CopyPagesFromApplication(bytes, read.Copy.get(), read.Size, read.Hashes);
  } else if (read.Rehash && !read.Copied) {
    read.Interrupted = !HashPages(bytes, read.Size, read.Hashes);
  } else {
    std::vector<uint64_t> hashes(read.Hashes.size());
    if (!HashPages(bytes, read.Size, hashes)) {
      read.Interrupted = true;
      return;
    }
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
      const auto& regions = read.Pages.Regions;
      size_t from = begin;
      if (!regions.empty()) {
        from = std::max<size_t>(begin, regions.back().Offset + regions.back().Size);
      }
      AddRegion(read.Pages, from, words + (from - begin), end - from);
    }
    if (read.SplitEdges && !read.Copied) {
      FragmentEdges(read.Address, read.Size, [&](size_t offset, size_t size) {
        const uint8_t* source = bytes + offset;
        const auto& regions = read.Pages.Regions;
        if (offset == 0 && !regions.empty() && regions.front().Offset == 0) {
          source = read.Pages.Data.data();
        } else if (offset != 0 && !regions.empty() &&
                   regions.back().Offset + regions.back().Size == read.Size) {
          source = read.Pages.Data.data() + read.Pages.Data.size() - size;
        }
        std::memcpy(offset == 0 ? read.First : read.Last, source, size);
      });
    }
  }
}

void UsmMemoryService::ReadPages(Lock& lock, PageRead& read) {
  lock.Unlock();
  t_InService = true;
  // A read of memory the application freed meanwhile may fault. Under /EHsc nothing then
  // releases the read of the allocation, so it ends here and the recording fails.
  const bool completed = RunWithoutFault(
      [](void* context) {
        auto& pages = *static_cast<PageRead*>(context);
        try {
          ReadPageBytes(pages);
        } catch (...) {
          pages.Interrupted = true;
        }
      },
      &read);
  read.Interrupted = read.Interrupted || !completed;
  lock.Relock();
}

bool UsmMemoryService::KeepReadLocked(PageRead& read,
                                      SplitWords* words,
                                      std::vector<Update>& updates) {
  if (read.ThroughDevice) {
    CheckMissedFaultsLocked();
  }
  const auto it = FindIdLocked(read.Address, read.Id);
  if (it == m_Allocations.end()) {
    KeepSpareLocked(std::move(read.Copy), read.Size);
    return true;
  }
  Allocation& allocation = it->second;
  // A command given to a device or found ended, or reserved, meanwhile changes what the read is
  // for, as does a fault of the host.
  if (allocation.Generation != read.Generation || allocation.Stale != read.Rehash ||
      (!read.Rehash && (!allocation.Pending.empty() || !allocation.Reservations.empty()))) {
    KeepSpareLocked(std::move(read.Copy), read.Size);
    return false;
  }
  allocation.Sealed = read.ThroughDevice && !ReadableLocked(read.Address, allocation);
  if (read.Rehash) {
    if (allocation.Plain) {
      ForgetSplitWordsLocked(read.Address, read.Size);
    }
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
  if (read.SplitEdges) {
    FragmentEdges(read.Address, read.Size, [&](size_t offset, size_t size) {
      const uint64_t start = read.Address + offset;
      const size_t at = start % WORD;
      auto& word = words->Words[start - at];
      word.Bytes += size;
      word.ReusedFrom = std::min(word.ReusedFrom, allocation.Reused);
      if (at == 0) {
        word.FirstUpdate = words->Updates.size();
      }
      word.Updates.push_back(words->Updates.size());
      if (allocation.Copy) {
        std::memcpy(reinterpret_cast<uint8_t*>(&word.Before) + at, allocation.Copy.get() + offset,
                    size);
        std::memset(reinterpret_cast<uint8_t*>(&word.SavedMask) + at, 0xFF, size);
      }
    });
  }
  if (allocation.Copy) {
    size_t at = 0;
    // The end of the words compared, which the next page may share.
    size_t compared = 0;
    for (const size_t index : read.Changed) {
      const auto [begin, end] = PageWords(read.Address, read.Size, index);
      const uint8_t* written = read.Bytes.data() + at;
      at += end - begin;
      const size_t from = std::max(begin, compared);
      AddChangedBytes(update, read.Address, from, written + (from - begin),
                      allocation.Copy.get() + from, end - from, m_Driver.IsAddress, read.Reused);
      compared = end;
      // Only the bytes of the page, whose hash they are.
      const size_t offset = index * PAGE_SIZE;
      std::memcpy(allocation.Copy.get() + offset, written + (offset - begin),
                  PageBytes(read.Size, index));
    }
  } else {
    update.Regions = std::move(read.Pages.Regions);
    update.Data = std::move(read.Pages.Data);
  }
  if (!read.Changed.empty() || !update.Regions.empty()) {
    ++allocation.Generation;
  }
  allocation.Reused = std::max(allocation.Reused, read.ReusedCount);
  allocation.Hashes = std::move(read.Hashes);
  if (read.SplitEdges) {
    // The copy now holds the bytes compared, including those of unchanged pages.
    FragmentEdges(read.Address, read.Size, [&](size_t offset, size_t size) {
      const uint64_t start = read.Address + offset;
      const size_t at = start % WORD;
      auto& word = words->Words.at(start - at);
      const auto* bytes =
          allocation.Copy ? allocation.Copy.get() + offset : (offset == 0 ? read.First : read.Last);
      std::memcpy(reinterpret_cast<uint8_t*>(&word.Now) + at, bytes, size);
      if (!update.Regions.empty()) {
        const auto& last = update.Regions.back();
        word.Changed |=
            offset == 0 ? update.Regions.front().Offset < size : last.Offset + last.Size > offset;
      }
    });
    words->Updates.push_back(std::move(update));
    return true;
  }
  AddUpdate(update, m_Driver.CreateCommandKey, updates);
  return true;
}

void UsmMemoryService::FinishSplitWordsLocked(SplitWords& words, std::vector<Update>& updates) {
  for (auto& [address, word] : words.Words) {
    const bool copied = word.SavedMask == UINT64_MAX;
    // A narrower capture may have recorded some bytes without enough of the word to translate
    // it. Keep the original bytes until a capture can compare the complete word.
    if (const auto it = m_PlainWords.find(address); it != m_PlainWords.end()) {
      const auto& old = it->second;
      word.Before = (word.Before & ~old.SavedMask) | (old.Before & old.SavedMask);
      word.SavedMask |= old.SavedMask;
      word.Changed |= old.Changed;
      word.ReusedFrom = std::min(word.ReusedFrom, old.ReusedFrom);
      m_PlainWords.erase(it);
    }
    if (word.Bytes != WORD) {
      if (word.Changed || word.ReusedFrom < ReusedCountLocked() || word.SavedMask == UINT64_MAX) {
        m_PlainWords[address] = word;
      }
      continue;
    }
    const bool now = m_Driver.IsAddress(word.Now);
    if (now && !copied) {
      m_PlainWords[address] = {word.Now, UINT64_MAX};
    }
    const size_t from = std::max(word.ReusedFrom, m_ReusedBase) - m_ReusedBase;
    const bool reused = now && PointsInto(word.Now, std::span(m_Reused).subspan(from));
    if (!word.Changed && !reused) {
      continue;
    }
    if (!now && (word.SavedMask != UINT64_MAX || !m_Driver.IsAddress(word.Before))) {
      continue;
    }
    for (const size_t index : word.Updates) {
      RemoveWordBytes(words.Updates[index], address);
    }
    auto& first = words.Updates[word.FirstUpdate];
    AddRegion(first, address - first.Address, reinterpret_cast<const uint8_t*>(&word.Now), WORD);
  }
  // Only the updates left after joining words take command keys.
  for (auto& update : words.Updates) {
    AddUpdate(update, m_Driver.CreateCommandKey, updates);
  }
}

void UsmMemoryService::ForgetSplitWordsLocked(uint64_t address, size_t size) {
  FragmentEdges(address, size,
                [&](size_t offset, size_t) { m_PlainWords.erase(WordStart(address + offset)); });
}

std::vector<Marker> UsmMemoryService::PinLocked(const Reached& allocations) {
  std::vector<Marker> pinned;
  for (const auto allocation : allocations) {
    for (const auto& pending : allocation->second.Pending) {
      const auto held = m_Markers.find(pending.EndMarker);
      if (held != m_Markers.end() && !held->second.Ended && !held->second.Covered &&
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
    if (!held.Ended && !held.Covered) {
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
      std::erase_if(m_Signals, [&](const auto& signal) {
        if (signal.second.EndMarker != pinned[i]) {
          return false;
        }
        DropLocked(signal.second.EndMarker);
        return true;
      });
    }
    DropLocked(pinned[i]);
  }
  return true;
}

bool UsmMemoryService::PollLocked(Allocation& allocation) {
  std::erase_if(allocation.Pending, [&](const PendingCommand& command) {
    const auto held = m_Markers.find(command.EndMarker);
    if (held != m_Markers.end() && !held->second.Ended && !held->second.Covered) {
      return false;
    }
    DropLocked(command.EndMarker);
    return true;
  });
  return !allocation.Pending.empty();
}

void UsmMemoryService::ForgetSignalLocked(uint64_t signal) {
  const auto it = m_Signals.find(signal);
  if (it == m_Signals.end()) {
    return;
  }
  const Marker marker = it->second.EndMarker;
  m_Signals.erase(it);
  if (marker != nullptr) {
    DropLocked(marker);
  } else {
    m_SubmissionFinished.notify_all();
  }
}

void UsmMemoryService::DropLocked(Marker marker) {
  const auto held = m_Markers.find(marker);
  if (held == m_Markers.end() || --held->second.Uses != 0) {
    return;
  }
  m_Markers.erase(held);
  m_Unreferenced.push_back(marker);
}

uint64_t UsmMemoryService::ReusedCountLocked() const {
  return m_ReusedBase + m_Reused.size();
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

void UsmMemoryService::FailLocked(std::string message) {
  if (!m_Failure) {
    m_Failure = std::move(message);
  }
}

void UsmMemoryService::NoMemoryLocked(size_t size) {
  FailLocked("The Level Zero recorder has no memory for a copy of " + std::to_string(size) +
             " bytes of host or shared memory a device may have written, by which it tells "
             "what the host wrote to the memory. Record the stream on a system with more "
             "memory.");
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
  FailLocked("Copies of host and shared memory, which tell what the host wrote to it from "
             "what a device wrote, would take more than the " +
             std::to_string(m_CopyLimit >> 20) +
             " MiB the Level Zero recorder keeps them to. Record the stream on a system with "
             "more memory.");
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
    if (!toHash && !allocation.Stale && allocation.Pending.empty()) {
      allocation.Sealed = false;
      ++allocation.Generation;
      continue;
    }
    FailLocked("The host touched shared memory that a device may have written while another "
               "thread kept the Level Zero recorder busy, so the recorder could not copy it "
               "first and cannot tell what the host wrote to it from what the device wrote.");
  }
}

UsmMemoryService::Allocations::iterator UsmMemoryService::EraseLocked(
    Allocations::iterator allocation) {
  if (allocation->second.Plain) {
    ForgetSplitWordsLocked(allocation->first, allocation->second.Size);
  }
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
