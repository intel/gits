// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "allocationMapService.h"

#include "zeDispatchAuto.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstring>
#include <iterator>
#include <sstream>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace gits::levelzero {

namespace {

constexpr size_t WORD_SIZE = sizeof(uint64_t);

std::string Hex(uint64_t value) {
  std::ostringstream stream;
  stream << "0x" << std::hex << value;
  return stream.str();
}

// The `size` bytes at `recorded` come from the stream, which no earlier check bounds. The end
// of bytes that wrap around the address space would sort before their start. Bytes of no size
// are placed as one byte.
void CheckEnd(uint64_t recorded, size_t size) {
  if (std::max<size_t>(size, 1) > UINT64_MAX - recorded) {
    throw std::runtime_error("The stream uses " + std::to_string(size) + " bytes of memory at " +
                             Hex(recorded) +
                             ", which run past the end of the address space; the stream is "
                             "damaged.");
  }
}

} // namespace

AllocationMapService& AllocationMapService::Get() {
  static AllocationMapService instance;
  return instance;
}

void AllocationMapService::Add(
    uint64_t recorded, void* replay, size_t size, AllocationKind kind, ze_module_handle_t module) {
  CheckEnd(recorded, size);
  const uint64_t end = recorded + size;
  // Plain memory keeps the bytes the new memory does not cover, where they are.
  std::vector<std::pair<uint64_t, Allocation>> uncovered;
  auto it = FirstOverlapping(recorded);
  while (it != m_Allocations.end() && (it->first < end || it->first == recorded)) {
    const auto& [start, old] = *it;
    if (old.Kind == AllocationKind::Plain) {
      if (start < recorded) {
        uncovered.push_back({start, {old.Replay, static_cast<size_t>(recorded - start), old.Kind}});
      }
      const uint64_t oldEnd = start + old.Size;
      if (end > recorded && oldEnd > end) {
        uncovered.push_back(
            {end, {old.Replay + (end - start), static_cast<size_t>(oldEnd - end), old.Kind}});
      }
    }
    it = m_Allocations.erase(it);
  }
  m_ReplayRanges.clear();
  m_Allocations.insert(uncovered.begin(), uncovered.end());
  m_Allocations[recorded] = {static_cast<uint8_t*>(replay), size, kind, module};
}

void AllocationMapService::Remove(uint64_t recorded) {
  m_ReplayRanges.clear();
  m_Allocations.erase(recorded);
}

std::vector<std::tuple<uint64_t, const void*, size_t>> AllocationMapService::PlainMemory() const {
  std::vector<std::tuple<uint64_t, const void*, size_t>> ranges;
  for (const auto& [recorded, allocation] : m_Allocations) {
    if (allocation.Kind == AllocationKind::Plain) {
      ranges.emplace_back(recorded, allocation.Replay, allocation.Size);
    }
  }
  return ranges;
}

void AllocationMapService::RemoveModule(ze_module_handle_t module) {
  m_ReplayRanges.clear();
  std::erase_if(m_Allocations,
                [&](const auto& allocation) { return allocation.second.Module == module; });
}

void* AllocationMapService::Use(uint64_t recorded, size_t size) {
  if (recorded == 0) {
    return nullptr;
  }
  if (size != UNKNOWN_BYTES) {
    CheckEnd(recorded, size);
  }
  const auto it = Containing(recorded, size == 0);
  if (it != m_Allocations.end()) {
    if (size == UNKNOWN_BYTES || recorded + size <= it->first + it->second.Size) {
      return it->second.Replay + (recorded - it->first);
    }
    // Bytes of plain memory that run past a buffer are placed apart from it, below.
    if (it->second.Kind != AllocationKind::Plain) {
      throw std::runtime_error("A Level Zero command of the stream uses the " +
                               std::to_string(size) + " bytes of memory at " + Hex(recorded) +
                               ", which run past the end of its allocation; the stream is "
                               "damaged.");
    }
  }
  if (size == UNKNOWN_BYTES) {
    throw std::runtime_error("A Level Zero command of the stream uses memory at " + Hex(recorded) +
                             ", which the stream did not allocate or freed before, and which "
                             "no earlier command or memory update used.");
  }
  if (AllocatedIn(recorded, size) != m_Allocations.end()) {
    throw std::runtime_error("A Level Zero command of the stream uses the " + std::to_string(size) +
                             " bytes of memory at " + Hex(recorded) +
                             ", which run into memory the stream allocated before.");
  }
  return PlacePlain(recorded, size);
}

uint8_t* AllocationMapService::UpdateTarget(uint64_t recorded, size_t size) {
  CheckEnd(recorded, size);
  if (const auto it = Containing(recorded, size == 0); it != m_Allocations.end()) {
    const auto& [start, allocation] = *it;
    if (allocation.Kind == AllocationKind::Device) {
      throw std::runtime_error("The stream updates the device memory at " + Hex(recorded) +
                               " from the host, which the recorder does not record; the "
                               "stream is damaged.");
    }
    if (allocation.Kind == AllocationKind::Function) {
      throw std::runtime_error("The stream updates the code of a device function at " +
                               Hex(recorded) + " from the host; the stream is damaged.");
    }
    if (recorded + size <= start + allocation.Size) {
      return allocation.Replay + (recorded - start);
    }
    if (allocation.Kind != AllocationKind::Plain) {
      throw std::runtime_error("The stream updates the memory at " + Hex(recorded) +
                               " beyond the end of its allocation; the stream is damaged.");
    }
  }
  if (const auto allocated = AllocatedIn(recorded, size); allocated != m_Allocations.end()) {
    throw std::runtime_error("The stream updates the " + std::to_string(size) +
                             " bytes of host memory at " + Hex(recorded) +
                             ", which run into memory allocated through Level Zero at " +
                             Hex(allocated->first) + "; the stream is damaged.");
  }
  return PlacePlain(recorded, size);
}

void* AllocationMapService::Find(uint64_t recorded, bool orEnd) const {
  const auto it = Containing(recorded, orEnd);
  return it != m_Allocations.end() ? it->second.Replay + (recorded - it->first) : nullptr;
}

void AllocationMapService::SetTranslateStoredAddresses(bool translate) {
  m_TranslateStoredAddresses = translate;
}

bool AllocationMapService::TranslatesStoredAddresses() const {
  return m_TranslateStoredAddresses;
}

uint64_t AllocationMapService::TranslateStoredAddress(uint64_t value) const {
  if (!m_TranslateStoredAddresses || value == 0) {
    return value;
  }
  const auto it = Containing(value, true);
  if (it == m_Allocations.end() || it->second.Kind == AllocationKind::Plain) {
    return value;
  }
  return reinterpret_cast<uintptr_t>(it->second.Replay) + (value - it->first);
}

size_t AllocationMapService::RecordedAddresses(uint8_t* data,
                                               size_t size,
                                               uint64_t source,
                                               size_t* ambiguous) const {
  if (!m_TranslateStoredAddresses) {
    return 0;
  }
  std::vector<Range>& ranges = m_ReplayRanges;
  if (ranges.empty()) {
    for (const auto& [recorded, allocation] : m_Allocations) {
      if (allocation.Kind != AllocationKind::Plain) {
        ranges.push_back(
            {reinterpret_cast<uintptr_t>(allocation.Replay), allocation.Size, recorded});
      }
    }
    std::ranges::sort(ranges, {}, &Range::Replay);
  }
  if (ranges.empty()) {
    return 0;
  }
  const uint64_t lowest = ranges.front().Replay;
  const uint64_t highest = ranges.back().Replay + ranges.back().Size;

  size_t changed = 0;
  for (size_t word = (WORD_SIZE - source % WORD_SIZE) % WORD_SIZE; word + WORD_SIZE <= size;
       word += WORD_SIZE) {
    uint64_t value = 0;
    std::memcpy(&value, data + word, WORD_SIZE);
    if (value < lowest || value > highest) {
      continue;
    }
    // The first range after the value: the one before holds it or ends at it, or neither.
    auto next = std::upper_bound(
        ranges.begin(), ranges.end(), value,
        [](uint64_t address, const Range& range) { return address < range.Replay; });
    const Range* holding = nullptr;
    const Range* ending = nullptr;
    while (next != ranges.begin()) {
      const Range& range = *--next;
      const uint64_t offset = value - range.Replay;
      if (offset < range.Size) {
        holding = &range;
      } else if (offset == range.Size) {
        ending = &range;
      }
      // Only the range right before can end where the holding one starts.
      if (range.Replay < value) {
        break;
      }
    }
    const Range* found = holding != nullptr ? holding : ending;
    if (found == nullptr) {
      continue;
    }
    const uint64_t recorded = found->Recorded + (value - found->Replay);
    if (ambiguous != nullptr && holding != nullptr && ending != nullptr &&
        ending->Recorded + ending->Size != recorded) {
      ++*ambiguous;
    }
    if (recorded != value) {
      std::memcpy(data + word, &recorded, WORD_SIZE);
      ++changed;
    }
  }
  return changed;
}

void AllocationMapService::TranslateStoredAddresses(uint64_t recorded,
                                                    uint8_t* data,
                                                    size_t size) const {
  if (!m_TranslateStoredAddresses) {
    return;
  }
  for (size_t word = (WORD_SIZE - recorded % WORD_SIZE) % WORD_SIZE; word + WORD_SIZE <= size;
       word += WORD_SIZE) {
    uint64_t value = 0;
    std::memcpy(&value, data + word, WORD_SIZE);
    const uint64_t translated = TranslateStoredAddress(value);
    if (translated != value) {
      std::memcpy(data + word, &translated, WORD_SIZE);
    }
  }
}

AllocationMapService::Allocations::const_iterator AllocationMapService::Containing(
    uint64_t recorded, bool allowEnd) const {
  auto it = m_Allocations.upper_bound(recorded);
  if (it == m_Allocations.begin()) {
    return m_Allocations.end();
  }
  --it;
  // Placing an adjacent plain buffer must not change translation of a stored end pointer.
  if (allowEnd && it->first == recorded && it->second.Kind == AllocationKind::Plain &&
      it != m_Allocations.begin()) {
    const auto previous = std::prev(it);
    if (previous->second.Kind != AllocationKind::Plain &&
        recorded - previous->first == previous->second.Size) {
      return previous;
    }
  }
  const auto offset = recorded - it->first;
  if (offset < it->second.Size ||
      (allowEnd && offset == it->second.Size && it->second.Kind != AllocationKind::Plain)) {
    return it;
  }
  return m_Allocations.end();
}

AllocationMapService::Allocations::const_iterator AllocationMapService::FirstOverlapping(
    uint64_t recorded) const {
  auto it = m_Allocations.lower_bound(recorded);
  if (it != m_Allocations.begin()) {
    const auto previous = std::prev(it);
    if (previous->first + previous->second.Size > recorded) {
      return previous;
    }
  }
  return it;
}

AllocationMapService::Allocations::const_iterator AllocationMapService::AllocatedIn(
    uint64_t recorded, size_t size) const {
  for (auto it = FirstOverlapping(recorded);
       it != m_Allocations.end() && it->first < recorded + size; ++it) {
    if (it->second.Kind != AllocationKind::Plain) {
      return it;
    }
  }
  return m_Allocations.end();
}

uint8_t* AllocationMapService::ReservePlainWindows(uint64_t recorded, size_t size) {
  const uint64_t first = recorded / PLAIN_WINDOW_SIZE;
  const uint64_t last = (recorded + std::max<size_t>(size, 1) - 1) / PLAIN_WINDOW_SIZE;
  const auto apart = [&] {
    return std::runtime_error("A Level Zero command of the stream uses the " +
                              std::to_string(size) + " bytes of host memory at " + Hex(recorded) +
                              ", which the application did not allocate through Level Zero and "
                              "which cross a boundary of " +
                              std::to_string(PLAIN_WINDOW_SIZE) +
                              " bytes of the address space where the player cannot keep them "
                              "together. GITS can't replay such commands yet.");
  };
  uint8_t* base = nullptr;
  for (uint64_t window = first; window <= last; ++window) {
    const auto reserved = m_PlainWindows.find(window);
    if (reserved == m_PlainWindows.end()) {
      continue;
    }
    uint8_t* at = reserved->second - (window - first) * PLAIN_WINDOW_SIZE;
    if (base != nullptr && at != base) {
      throw apart();
    }
    base = at;
  }
  if (base == nullptr) {
    base = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, (last - first + 1) * PLAIN_WINDOW_SIZE, MEM_RESERVE, PAGE_NOACCESS));
    if (base == nullptr) {
      throw std::runtime_error("Could not reserve address space for the host memory of the "
                               "stream at " +
                               Hex(recorded) + ": error " + std::to_string(GetLastError()));
    }
    for (uint64_t window = first; window <= last; ++window) {
      m_PlainWindows[window] = base + (window - first) * PLAIN_WINDOW_SIZE;
    }
    return base;
  }
  for (uint64_t window = first; window <= last; ++window) {
    if (m_PlainWindows.contains(window)) {
      continue;
    }
    uint8_t* at = base + (window - first) * PLAIN_WINDOW_SIZE;
    if (VirtualAlloc(at, PLAIN_WINDOW_SIZE, MEM_RESERVE, PAGE_NOACCESS) != at) {
      throw apart();
    }
    m_PlainWindows[window] = at;
  }
  return base;
}

uint8_t* AllocationMapService::PlacePlain(uint64_t recorded, size_t size) {
  uint8_t* replay = ReservePlainWindows(recorded, size) + recorded % PLAIN_WINDOW_SIZE;
  const uint64_t last = recorded + std::max<size_t>(size, 1);
  // Windows reserved apart are regions of their own, which memory is committed in apart.
  for (uint64_t from = recorded; from < last;) {
    const uint64_t to = std::min(last, (from / PLAIN_WINDOW_SIZE + 1) * PLAIN_WINDOW_SIZE);
    if (VirtualAlloc(replay + (from - recorded), to - from, MEM_COMMIT, PAGE_READWRITE) ==
        nullptr) {
      throw std::runtime_error("Could not commit the " + std::to_string(size) +
                               " bytes of host memory of the stream at " + Hex(recorded) +
                               ": error " + std::to_string(GetLastError()));
    }
    from = to;
  }
  if (size == 0) {
    return replay;
  }

  // The plain memory that touches the bytes where they are next to it becomes one with them.
  const uintptr_t offset = reinterpret_cast<uintptr_t>(replay) - recorded;
  const auto adjoins = [&](Allocations::const_iterator it) {
    return it->second.Kind == AllocationKind::Plain &&
           reinterpret_cast<uintptr_t>(it->second.Replay) - it->first == offset;
  };
  uint64_t begin = recorded;
  uint64_t end = recorded + size;
  auto it = m_Allocations.lower_bound(begin);
  if (it != m_Allocations.begin()) {
    const auto previous = std::prev(it);
    if (adjoins(previous) && previous->first + previous->second.Size >= begin) {
      it = previous;
    }
  }
  while (it != m_Allocations.end() && it->first <= end && adjoins(it)) {
    begin = std::min(begin, it->first);
    end = std::max<uint64_t>(end, it->first + it->second.Size);
    it = m_Allocations.erase(it);
  }
  m_Allocations[begin] = {replay - (recorded - begin), static_cast<size_t>(end - begin),
                          AllocationKind::Plain};
  return replay;
}

void MapAllocation(
    const MemoryArgument& recorded, void* replay, size_t size, AllocationKind kind, bool imported) {
  if (recorded.Value == 0 || replay == nullptr) {
    return;
  }
  if (!imported && (kind == AllocationKind::Host || kind == AllocationKind::Shared)) {
    std::memset(replay, 0, size);
  }
  AllocationMapService::Get().Add(recorded.Value, replay, size, kind);
}

void MapGlobalPointer(const MemoryArgument& recorded, ze_module_handle_t module, const char* name) {
  if (recorded.Value == 0) {
    return;
  }
  size_t size = 0;
  void* pointer = nullptr;
  const ze_result_t result = g_DispatchTable.zeModuleGetGlobalPointer.load(
      std::memory_order_acquire)(module, name, &size, &pointer);
  if (result != ZE_RESULT_SUCCESS || pointer == nullptr) {
    throw std::runtime_error(std::string("Could not get the address and size of the global "
                                         "variable ") +
                             name + " of a Level Zero module: " + Hex(result));
  }
  AllocationMapService::Get().Add(recorded.Value, pointer, size, AllocationKind::Global, module);
}

void MapFunctionPointer(uint64_t recorded, void* replay, ze_module_handle_t module) {
  if (recorded == 0 || replay == nullptr) {
    return;
  }
  AllocationMapService::Get().Add(recorded, replay, 0, AllocationKind::Function, module);
}

void UnmapModule(ze_module_handle_t module) {
  if (module != nullptr) {
    AllocationMapService::Get().RemoveModule(module);
  }
}

void UnmapAllocation(const MemoryArgument& recorded) {
  AllocationMapService::Get().Remove(recorded.Value);
}

void MapIpcAllocation(const MemoryArgument& recorded, ze_context_handle_t context, void* replay) {
  if (recorded.Value == 0 || replay == nullptr) {
    return;
  }
  void* base = nullptr;
  size_t size = 0;
  const ze_result_t result = g_DispatchTable.zeMemGetAddressRange.load(std::memory_order_acquire)(
      context, replay, &base, &size);
  if (result != ZE_RESULT_SUCCESS || base == nullptr) {
    throw std::runtime_error("Could not get the size of memory opened through a Level Zero IPC "
                             "handle: " +
                             Hex(result));
  }
  const size_t offset = static_cast<uint8_t*>(replay) - static_cast<uint8_t*>(base);
  AllocationMapService::Get().Add(recorded.Value, replay, size - offset, AllocationKind::Device);
}

const void* AddressHint(const MemoryArgument& recorded) {
  return recorded.Value == 0 ? nullptr : AllocationMapService::Get().Find(recorded.Value);
}

} // namespace gits::levelzero
