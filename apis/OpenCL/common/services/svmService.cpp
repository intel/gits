// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "svmService.h"

#include <algorithm>
#include <cstring>
#include <iterator>
#include <memory>

namespace gits::opencl {

SvmService& SvmService::Get() {
  static SvmService* instance = new SvmService();
  return *instance;
}

void SvmService::Allocated(uint64_t recorded, uint64_t size, void* replayed) {
  const std::lock_guard lock(m_Mutex);
  const uint64_t extent = std::max<uint64_t>(size, 1);
  const auto replayedStart = reinterpret_cast<uintptr_t>(replayed);
  auto next = m_ByReplayed.lower_bound(replayedStart);
  if (next != m_ByReplayed.begin()) {
    const auto before = std::prev(next);
    if (replayedStart - before->first < std::max<uint64_t>(before->second->second.Size, 1)) {
      EraseLocked(before->second);
    }
  }
  while (next != m_ByReplayed.end() && next->first - replayedStart < extent) {
    EraseLocked((next++)->second);
  }
  auto it = m_Allocations.lower_bound(recorded);
  if (it != m_Allocations.begin()) {
    const auto before = std::prev(it);
    if (recorded - before->first < before->second.Size) {
      EraseLocked(before);
    }
  }
  while (it != m_Allocations.end() && it->first - recorded < extent) {
    it = EraseLocked(it);
  }
  const auto allocation = m_Allocations.emplace(recorded, Allocation{size, replayed, ++m_LastId});
  m_ByReplayed[replayedStart] = allocation.first;
}

void SvmService::Freed(uint64_t recorded) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Allocations.find(recorded);
  if (it != m_Allocations.end()) {
    EraseLocked(it);
  }
}

uint64_t SvmService::AllocationAt(uint64_t recorded) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Allocations.find(recorded);
  return it != m_Allocations.end() ? it->second.Id : 0;
}

void SvmService::Freed(uint64_t recorded, uint64_t id) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Allocations.find(recorded);
  if (it != m_Allocations.end() && it->second.Id == id) {
    EraseLocked(it);
  }
}

std::map<uint64_t, SvmService::Allocation>::iterator SvmService::EraseLocked(
    std::map<uint64_t, Allocation>::iterator allocation) {
  m_ByReplayed.erase(reinterpret_cast<uintptr_t>(allocation->second.Replayed));
  return m_Allocations.erase(allocation);
}

void CL_CALLBACK SvmService::ForgetQueuedFree(cl_event, cl_int status, void* queuedFree) {
  const std::unique_ptr<Allocations> allocations(static_cast<Allocations*>(queuedFree));
  if (status != CL_COMPLETE) {
    return;
  }
  for (const auto& [recorded, id] : *allocations) {
    Get().Freed(recorded, id);
  }
}

bool SvmService::HasAllocations() {
  const std::lock_guard lock(m_Mutex);
  return !m_Allocations.empty();
}

void* SvmService::Find(uint64_t recorded) {
  const std::lock_guard lock(m_Mutex);
  return FindLocked(recorded);
}

void* SvmService::FindIncludingEnd(uint64_t recorded) {
  const std::lock_guard lock(m_Mutex);
  return FindIncludingEndLocked(recorded);
}

size_t SvmService::TranslateAddresses(uint8_t* data,
                                      size_t size,
                                      const void* destination,
                                      size_t* ambiguous) {
  const std::lock_guard lock(m_Mutex);
  const auto target = reinterpret_cast<uintptr_t>(destination);
  auto holding = m_ByReplayed.upper_bound(target);
  if (holding == m_ByReplayed.begin()) {
    return 0;
  }
  --holding;
  if (target - holding->first >= holding->second->second.Size) {
    return 0;
  }
  constexpr size_t WORD = sizeof(uint64_t);
  return TranslateWordsLocked(data, size, (WORD - target % WORD) % WORD, ambiguous);
}

size_t SvmService::TranslateValueAddresses(uint8_t* data, size_t size, size_t* ambiguous) {
  const std::lock_guard lock(m_Mutex);
  if (m_Allocations.empty()) {
    return 0;
  }
  return TranslateWordsLocked(data, size, 0, ambiguous);
}

size_t SvmService::TranslateWordsLocked(uint8_t* data,
                                        size_t size,
                                        size_t first,
                                        size_t* ambiguous) const {
  size_t translated = 0;
  constexpr size_t WORD = sizeof(uint64_t);
  for (size_t offset = first; offset + WORD <= size; offset += WORD) {
    uint64_t word{};
    std::memcpy(&word, data + offset, WORD);
    const auto replayed = reinterpret_cast<uintptr_t>(FindIncludingEndLocked(word));
    if (ambiguous != nullptr && replayed != 0 && StartsOneAndEndsAnotherLocked(word)) {
      ++*ambiguous;
    }
    if (replayed != 0 && replayed != word) {
      const uint64_t address = replayed;
      std::memcpy(data + offset, &address, WORD);
      ++translated;
    }
  }
  return translated;
}

size_t SvmService::RecordedAddresses(uint8_t* data,
                                     size_t size,
                                     const void* source,
                                     size_t* ambiguous) {
  const std::lock_guard lock(m_Mutex);
  const auto none = m_ByReplayed.end();
  if (m_ByReplayed.empty()) {
    return 0;
  }
  // The allocation that holds `address` in the replay, or that ends at it if `end`.
  const auto find = [&](uint64_t address, bool end) {
    const uint64_t byte = address - (end ? 1 : 0);
    auto it = m_ByReplayed.upper_bound(byte);
    if (it == m_ByReplayed.begin()) {
      return none;
    }
    --it;
    return byte - it->first < it->second->second.Size ? it : none;
  };
  size_t changed = 0;
  constexpr size_t WORD = sizeof(uint64_t);
  const auto start = reinterpret_cast<uintptr_t>(source);
  for (size_t offset = (WORD - start % WORD) % WORD; offset + WORD <= size; offset += WORD) {
    uint64_t word{};
    std::memcpy(&word, data + offset, WORD);
    if (word == 0) {
      continue;
    }
    const auto holding = find(word, false);
    const auto ending = find(word, true);
    const auto allocation = holding != none ? holding : ending;
    if (allocation == none) {
      continue;
    }
    const uint64_t recorded = allocation->second->first + (word - allocation->first);
    if (ambiguous != nullptr && holding != none && ending != none &&
        ending->second->first + (word - ending->first) != recorded) {
      ++*ambiguous;
    }
    if (recorded != word) {
      std::memcpy(data + offset, &recorded, WORD);
      ++changed;
    }
  }
  return changed;
}

void* SvmService::FindLocked(uint64_t recorded) const {
  auto it = m_Allocations.upper_bound(recorded);
  if (it == m_Allocations.begin()) {
    return nullptr;
  }
  --it;
  const uint64_t offset = recorded - it->first;
  if (offset >= it->second.Size) {
    return nullptr;
  }
  return static_cast<uint8_t*>(it->second.Replayed) + offset;
}

void* SvmService::FindIncludingEndLocked(uint64_t recorded) const {
  if (void* replayed = FindLocked(recorded)) {
    return replayed;
  }
  void* last = recorded != 0 ? FindLocked(recorded - 1) : nullptr;
  return last != nullptr ? static_cast<uint8_t*>(last) + 1 : nullptr;
}

bool SvmService::StartsOneAndEndsAnotherLocked(uint64_t recorded) const {
  if (recorded == 0) {
    return false;
  }
  const auto* start = static_cast<uint8_t*>(FindLocked(recorded));
  const auto* last = static_cast<uint8_t*>(FindLocked(recorded - 1));
  // Within one allocation the byte before is just before.
  return start != nullptr && last != nullptr && last + 1 != start;
}

} // namespace gits::opencl
