// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "hostMemoryService.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace gits::opencl {

void HostMemoryService::KeepUntilFinished(GITSKey queue, std::vector<uint8_t> memory) {
  m_ByQueue[queue].push_back(std::move(memory));
}

void HostMemoryService::Finished(GITSKey queue) {
  m_ByQueue.erase(queue);
  m_Released.clear();
}

void HostMemoryService::Waited() {
  m_Released.clear();
}

void HostMemoryService::KeepForBuffer(GITSKey buffer, std::vector<uint8_t> memory) {
  m_ByBuffer[buffer] = std::move(memory);
}

void HostMemoryService::Released(GITSKey key) {
  if (const auto queue = m_ByQueue.find(key); queue != m_ByQueue.end()) {
    std::move(queue->second.begin(), queue->second.end(), std::back_inserter(m_Released));
    m_ByQueue.erase(queue);
  }
  if (const auto buffer = m_ByBuffer.find(key); buffer != m_ByBuffer.end()) {
    m_Released.push_back(std::move(buffer->second));
    m_ByBuffer.erase(buffer);
  }
  m_Mapped.erase(m_Mapped.lower_bound({key, 0}), m_Mapped.upper_bound({key, UINT64_MAX}));
}

void HostMemoryService::Mapped(GITSKey buffer, uint64_t recorded, void* address) {
  m_Mapped[{buffer, recorded}].push_back(address);
}

void* HostMemoryService::FindMapped(GITSKey buffer, uint64_t recorded) const {
  const auto found = m_Mapped.find({buffer, recorded});
  return found == m_Mapped.end() ? nullptr : found->second.back();
}

void HostMemoryService::Unmapped(GITSKey buffer, uint64_t recorded) {
  const auto found = m_Mapped.find({buffer, recorded});
  if (found == m_Mapped.end()) {
    return;
  }
  found->second.pop_back();
  if (found->second.empty()) {
    m_Mapped.erase(found);
  }
}

} // namespace gits::opencl
