// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "allocationMapService.h"

#include "zeDispatchAuto.h"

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

constexpr size_t PAGE_SIZE = 4096;
constexpr size_t WORD_SIZE = sizeof(uint64_t);

std::string Hex(uint64_t value) {
  std::ostringstream stream;
  stream << "0x" << std::hex << value;
  return stream.str();
}

} // namespace

AllocationMapService& AllocationMapService::Get() {
  static AllocationMapService instance;
  return instance;
}

void AllocationMapService::Add(
    uint64_t recorded, void* replay, size_t size, AllocationKind kind, ze_module_handle_t module) {
  const uint64_t end = recorded + size;
  // Plain memory keeps the bytes the new memory does not cover, where they are.
  std::vector<std::pair<uint64_t, Allocation>> uncovered;
  auto it = m_Allocations.lower_bound(recorded);
  if (it != m_Allocations.begin()) {
    const auto previous = std::prev(it);
    if (previous->first + previous->second.Size > recorded) {
      it = previous;
    }
  }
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
  m_Allocations.insert(uncovered.begin(), uncovered.end());
  m_Allocations[recorded] = {static_cast<uint8_t*>(replay), size, kind, module};
}

void AllocationMapService::Remove(uint64_t recorded) {
  m_Allocations.erase(recorded);
}

void AllocationMapService::RemoveModule(ze_module_handle_t module) {
  std::erase_if(m_Allocations,
                [&](const auto& allocation) { return allocation.second.Module == module; });
}

void* AllocationMapService::Use(uint64_t recorded, size_t size) {
  if (recorded == 0) {
    return nullptr;
  }
  const auto it = Containing(recorded, size == 0);
  if (it != m_Allocations.end()) {
    const auto& [start, allocation] = *it;
    if (allocation.Kind == AllocationKind::Plain && recorded + size > start + allocation.Size) {
      throw std::runtime_error(
          "A Level Zero command of the stream uses the " + std::to_string(size) +
          " bytes of host memory at " + Hex(recorded) +
          ", which the application did not allocate through Level Zero, and only some of "
          "them were used by an earlier command. GITS can't replay such commands yet: it keeps "
          "the bytes each command used first apart.");
    }
    return allocation.Replay + (recorded - start);
  }
  if (size == 0) {
    throw std::runtime_error("A Level Zero command of the stream uses memory at " + Hex(recorded) +
                             ", which the stream did not allocate or freed before, and which "
                             "no earlier command or memory update used.");
  }
  if (Overlaps(recorded, size)) {
    throw std::runtime_error("A Level Zero command of the stream uses the " + std::to_string(size) +
                             " bytes of memory at " + Hex(recorded) +
                             ", which run into memory the stream allocated or used before.");
  }
  return AddPlain(recorded, size);
}

uint8_t* AllocationMapService::UpdateTarget(uint64_t recorded, size_t size) {
  const auto it = Containing(recorded, size == 0);
  if (it != m_Allocations.end()) {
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
  // The recorder replaces the plain memory that was freed by that of a later command.
  auto first = m_Allocations.lower_bound(recorded);
  if (first != m_Allocations.begin()) {
    const auto previous = std::prev(first);
    if (previous->first + previous->second.Size > recorded) {
      first = previous;
    }
  }
  auto last = first;
  for (; last != m_Allocations.end() && last->first < recorded + size; ++last) {
    if (last->second.Kind != AllocationKind::Plain) {
      throw std::runtime_error("The stream updates the " + std::to_string(size) +
                               " bytes of host memory at " + Hex(recorded) +
                               ", which run into memory allocated through Level Zero at " +
                               Hex(last->first) + "; the stream is damaged.");
    }
  }
  m_Allocations.erase(first, last);
  return AddPlain(recorded, size);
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

bool AllocationMapService::Overlaps(uint64_t recorded, size_t size) const {
  const auto next = m_Allocations.lower_bound(recorded);
  if (next != m_Allocations.end() && next->first < recorded + size) {
    return true;
  }
  if (next == m_Allocations.begin()) {
    return false;
  }
  const auto previous = std::prev(next);
  return previous->first + previous->second.Size > recorded;
}

uint8_t* AllocationMapService::AddPlain(uint64_t recorded, size_t size) {
  // The buffer keeps the offset of the memory in its page, which copies may depend on.
  const size_t pageOffset = static_cast<size_t>(recorded % PAGE_SIZE);
  auto buffer = std::make_unique<uint8_t[]>(size + pageOffset + PAGE_SIZE);
  const uintptr_t base = reinterpret_cast<uintptr_t>(buffer.get());
  uint8_t* replay = buffer.get() + ((PAGE_SIZE - base % PAGE_SIZE) % PAGE_SIZE) + pageOffset;
  m_PlainBuffers.push_back(std::move(buffer));
  m_Allocations[recorded] = {replay, size, AllocationKind::Plain};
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

} // namespace gits::levelzero
