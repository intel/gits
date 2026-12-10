// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "memoryMappingCaptureLayer.h"
#include "mapTrackingService.h"

#include <algorithm>
#include <cstddef>

namespace gits {
namespace vulkan {

void MemoryMappingCaptureLayer::Post(vkMapMemoryCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_ppData.Value ||
      !*command.m_ppData.Value) {
    return;
  }
  m_Service.StoreData(command.m_memory.Key, command.m_offset.Value, command.m_size.Value,
                      command.m_ppData.Value);
}

void MemoryMappingCaptureLayer::Post(vkMapMemory2Command& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pMemoryMapInfo.Value ||
      command.m_pMemoryMapInfo.HandleKeys.empty() || !command.m_ppData.Value ||
      !*command.m_ppData.Value) {
    return;
  }
  m_Service.StoreData(command.m_pMemoryMapInfo.HandleKeys[0],
                      command.m_pMemoryMapInfo.Value->offset, command.m_pMemoryMapInfo.Value->size,
                      command.m_ppData.Value);
}

void MemoryMappingCaptureLayer::Post(vkMapMemory2KHRCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pMemoryMapInfo.Value ||
      command.m_pMemoryMapInfo.HandleKeys.empty() || !command.m_ppData.Value ||
      !*command.m_ppData.Value) {
    return;
  }
  m_Service.StoreData(command.m_pMemoryMapInfo.HandleKeys[0],
                      command.m_pMemoryMapInfo.Value->offset, command.m_pMemoryMapInfo.Value->size,
                      command.m_ppData.Value);
}

void MemoryMappingCaptureLayer::Pre(vkUnmapMemoryCommand& command) {
  m_Service.RemoveData(command.m_memory.Key);
}

void MemoryMappingCaptureLayer::Pre(vkUnmapMemory2Command& command) {
  if (!command.m_pMemoryUnmapInfo.Value || command.m_pMemoryUnmapInfo.HandleKeys.empty()) {
    return;
  }
  m_Service.RemoveData(command.m_pMemoryUnmapInfo.HandleKeys[0]);
}

void MemoryMappingCaptureLayer::Pre(vkUnmapMemory2KHRCommand& command) {
  if (!command.m_pMemoryUnmapInfo.Value || command.m_pMemoryUnmapInfo.HandleKeys.empty()) {
    return;
  }
  m_Service.RemoveData(command.m_pMemoryUnmapInfo.HandleKeys[0]);
}

void MemoryMappingCaptureLayer::Pre(vkFlushMappedMemoryRangesCommand& command) {
  const std::size_t count = std::min<std::size_t>(command.m_pMemoryRanges.Size,
                                                  command.m_pMemoryRanges.HandleKeys.size());
  for (std::size_t index = 0; index < count; ++index) {
    m_Service.SnapshotMapped(command.m_pMemoryRanges.HandleKeys[index]);
  }
}

void MemoryMappingCaptureLayer::Post(vkInvalidateMappedMemoryRangesCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pMemoryRanges.Value) {
    return;
  }
  const std::size_t count = std::min<std::size_t>(command.m_pMemoryRanges.Size,
                                                  command.m_pMemoryRanges.HandleKeys.size());
  for (std::size_t index = 0; index < count; ++index) {
    const VkMappedMemoryRange& range = command.m_pMemoryRanges.Value[index];
    m_Service.RefreshMapped(command.m_pMemoryRanges.HandleKeys[index], range.offset, range.size);
  }
}

void MemoryMappingCaptureLayer::Pre(vkQueueSubmitCommand&) {
  m_Service.SnapshotAllMapped();
}

void MemoryMappingCaptureLayer::Pre(vkQueueSubmit2Command&) {
  m_Service.SnapshotAllMapped();
}

void MemoryMappingCaptureLayer::Pre(vkQueueSubmit2KHRCommand&) {
  m_Service.SnapshotAllMapped();
}

} // namespace vulkan
} // namespace gits
