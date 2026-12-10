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

void MemoryMappingCaptureLayer::Post(vkWaitForFencesCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Service.RefreshCoherentMapped();
  }
}

void MemoryMappingCaptureLayer::Post(vkGetFenceStatusCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Service.RefreshCoherentMapped();
  }
}

void MemoryMappingCaptureLayer::Post(vkQueueWaitIdleCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Service.RefreshCoherentMapped();
  }
}

void MemoryMappingCaptureLayer::Post(vkDeviceWaitIdleCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Service.RefreshCoherentMapped();
  }
}

void MemoryMappingCaptureLayer::Post(vkWaitSemaphoresCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Service.RefreshCoherentMapped();
  }
}

void MemoryMappingCaptureLayer::Post(vkWaitSemaphoresKHRCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Service.RefreshCoherentMapped();
  }
}

void MemoryMappingCaptureLayer::Post(vkGetSemaphoreCounterValueCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Service.RefreshCoherentMapped();
  }
}

void MemoryMappingCaptureLayer::Post(vkGetSemaphoreCounterValueKHRCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Service.RefreshCoherentMapped();
  }
}

void MemoryMappingCaptureLayer::Post(vkGetEventStatusCommand& command) {
  if (command.m_Return.Value == VK_EVENT_SET) {
    m_Service.RefreshCoherentMapped();
  }
}

void MemoryMappingCaptureLayer::Post(vkGetPhysicalDeviceMemoryPropertiesCommand& command) {
  if (!command.m_pMemoryProperties.Value) {
    return;
  }
  m_Service.StorePhysicalDeviceMemoryProperties(command.m_physicalDevice.Key,
                                                *command.m_pMemoryProperties.Value);
}

void MemoryMappingCaptureLayer::Post(vkGetPhysicalDeviceMemoryProperties2Command& command) {
  if (!command.m_pMemoryProperties.Value) {
    return;
  }
  m_Service.StorePhysicalDeviceMemoryProperties(
      command.m_physicalDevice.Key, command.m_pMemoryProperties.Value->memoryProperties);
}

void MemoryMappingCaptureLayer::Post(vkGetPhysicalDeviceMemoryProperties2KHRCommand& command) {
  if (!command.m_pMemoryProperties.Value) {
    return;
  }
  m_Service.StorePhysicalDeviceMemoryProperties(
      command.m_physicalDevice.Key, command.m_pMemoryProperties.Value->memoryProperties);
}

void MemoryMappingCaptureLayer::Post(vkCreateInstanceCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS && command.m_pCreateInfo.Value) {
    const VkApplicationInfo* appInfo = command.m_pCreateInfo.Value->pApplicationInfo;
    m_Service.StoreInstanceApiVersion(command.m_pInstance.Key, appInfo && appInfo->apiVersion
                                                                   ? appInfo->apiVersion
                                                                   : VK_API_VERSION_1_0);
  }
}

void MemoryMappingCaptureLayer::Post(vkEnumeratePhysicalDevicesCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS && command.m_Return.Value != VK_INCOMPLETE) ||
      !command.m_pPhysicalDevices.Value) {
    return;
  }
  for (GITSKey physicalDeviceKey : command.m_pPhysicalDevices.Keys) {
    m_Service.StorePhysicalDeviceInstance(physicalDeviceKey, command.m_instance.Key);
  }
}

void MemoryMappingCaptureLayer::Post(vkFreeMemoryCommand& command) {
  m_Service.RemoveAllocationInfo(command.m_memory.Key);
}

} // namespace vulkan
} // namespace gits
