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

void CopyToMappedRegion(const MappedRegion& region, const std::vector<uint8_t>& data) {
  auto* const address = static_cast<uint8_t*>(region.Address);
  if (!region.IsImage) {
    std::copy(data.begin(), data.end(), address);
    return;
  }
  if (region.RowBytes == 0) {
    return;
  }
  const size_t recordedRowPitch =
      region.RecordedRowPitch != 0 ? region.RecordedRowPitch : region.RowBytes;
  const size_t recordedSlicePitch =
      region.RecordedSlicePitch != 0 ? region.RecordedSlicePitch : recordedRowPitch * region.Rows;
  const size_t rowPitch = region.RowPitch != 0 ? region.RowPitch : region.RowBytes;
  const size_t slicePitch = region.SlicePitch != 0 ? region.SlicePitch : rowPitch * region.Rows;
  for (size_t slice = 0; slice < region.Slices; ++slice) {
    for (size_t row = 0; row < region.Rows; ++row) {
      const size_t source = slice * recordedSlicePitch + row * recordedRowPitch;
      if (source >= data.size()) {
        return;
      }
      const size_t bytes = std::min(region.RowBytes, data.size() - source);
      std::copy_n(data.data() + source, bytes, address + slice * slicePitch + row * rowPitch);
    }
  }
}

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

void HostMemoryService::Mapped(GITSKey memObject, uint64_t recorded, const MappedRegion& region) {
  m_Mapped[{memObject, recorded}].push_back(region);
}

const MappedRegion* HostMemoryService::FindMapped(GITSKey memObject, uint64_t recorded) const {
  const auto found = m_Mapped.find({memObject, recorded});
  return found == m_Mapped.end() ? nullptr : &found->second.back();
}

void HostMemoryService::Unmapped(GITSKey memObject, uint64_t recorded) {
  const auto found = m_Mapped.find({memObject, recorded});
  if (found == m_Mapped.end()) {
    return;
  }
  found->second.pop_back();
  if (found->second.empty()) {
    m_Mapped.erase(found);
  }
}

} // namespace gits::opencl
