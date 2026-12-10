// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "memoryMappingCaptureLayer.h"
#include "log.h"
#include "mapTrackingService.h"
#include "vulkanHelpers.h"

#include <algorithm>
#include <cstddef>
#include <cstring>
#include <utility>

namespace gits {
namespace vulkan {

thread_local MemoryMappingCaptureLayer::DeviceCreateInfo
    MemoryMappingCaptureLayer::s_DeviceCreateInfo;
thread_local MemoryMappingCaptureLayer::AllocationState
    MemoryMappingCaptureLayer::s_AllocationState;

void MemoryMappingCaptureLayer::Pre(vkCreateDeviceCommand& command) {
  s_DeviceCreateInfo = {};
  if (!command.m_pCreateInfo.Value || !command.m_pDevice.Value) {
    return;
  }

#ifdef GITS_PLATFORM_WINDOWS
  // Write watch tracking of mapped memory imports GITS-allocated host memory into allocations.
  VkDeviceCreateInfo* createInfo = command.m_pCreateInfo.Value;
  std::vector<const char*> extensions(createInfo->ppEnabledExtensionNames,
                                      createInfo->ppEnabledExtensionNames +
                                          createInfo->enabledExtensionCount);
  s_DeviceCreateInfo.HostPointerImportAlignment =
      m_Service.QueryHostPointerImport(command.m_physicalDevice, extensions);
  if (!s_DeviceCreateInfo.HostPointerImportAlignment ||
      std::any_of(extensions.begin(), extensions.end(), [](const char* extension) {
        return std::strcmp(extension, VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME) == 0;
      })) {
    return;
  }
  s_DeviceCreateInfo.Extensions = std::move(extensions);
  s_DeviceCreateInfo.Extensions.push_back(VK_EXT_EXTERNAL_MEMORY_HOST_EXTENSION_NAME);
  s_DeviceCreateInfo.CreateInfoPtr = createInfo;
  s_DeviceCreateInfo.CreateInfoModified = *createInfo;
  s_DeviceCreateInfo.CreateInfoModified.enabledExtensionCount =
      static_cast<uint32_t>(s_DeviceCreateInfo.Extensions.size());
  s_DeviceCreateInfo.CreateInfoModified.ppEnabledExtensionNames =
      s_DeviceCreateInfo.Extensions.data();
  command.m_pCreateInfo.Value = &s_DeviceCreateInfo.CreateInfoModified;
#endif
}

void MemoryMappingCaptureLayer::Post(vkCreateDeviceCommand& command) {
  // The extension GITS enables for itself must not reach the stream.
  if (s_DeviceCreateInfo.CreateInfoPtr) {
    command.m_pCreateInfo.Value = s_DeviceCreateInfo.CreateInfoPtr;
  }
  const std::optional<VkDeviceSize> hostPointerImportAlignment =
      s_DeviceCreateInfo.HostPointerImportAlignment;
  s_DeviceCreateInfo = {};

  if (command.m_Return.Value != VK_SUCCESS || !command.m_pDevice.Value ||
      (*command.m_pDevice.Value == VK_NULL_HANDLE) || !command.m_pCreateInfo.Value) {
    return;
  }

  m_Service.StoreDevice(command.m_pDevice.Key, command.m_physicalDevice,
                        GetDeviceGroupSize(*command.m_pCreateInfo.Value));
  if (hostPointerImportAlignment) {
    m_Service.StoreHostPointerImport(command.m_pDevice.Key, hostPointerImportAlignment.value());
  }
}

void MemoryMappingCaptureLayer::Pre(vkAllocateMemoryCommand& command) {
  s_AllocationState = {};
  if (!command.m_pAllocateInfo.Value || !command.m_pMemory.Value) {
    return;
  }

  auto* allocateInfo = command.m_pAllocateInfo.Value;
  s_AllocationState.AllocationSize = allocateInfo->allocationSize;
  if (!m_Service.IsMemoryMappable(command.m_device.Key, allocateInfo->memoryTypeIndex)) {
    return;
  }

  s_AllocationState.ExternalMemory =
      m_Service.EnableExternalMemory(command.m_device.Key, command.m_device.Value, allocateInfo,
                                     s_AllocationState.HostPointerInfo);
}

void MemoryMappingCaptureLayer::Post(vkAllocateMemoryCommand& command) {
  if (!command.m_pAllocateInfo.Value || !command.m_pMemory.Value) {
    return;
  }

  // Must run before OnPostAllocateMemory, which prepends its own pNext node and would otherwise
  // chain it onto the import struct, leaving the import in what the encoder serializes.
  m_Service.UnlinkExternalMemory(command.m_pAllocateInfo.Value, s_AllocationState.HostPointerInfo,
                                 s_AllocationState.AllocationSize);

  if (command.m_Return.Value != VK_SUCCESS) {
    m_Service.ReleaseExternalMemory(s_AllocationState.ExternalMemory);
    return;
  }

  if (!m_Service.IsMemoryMappable(command.m_device.Key,
                                  command.m_pAllocateInfo.Value->memoryTypeIndex)) {
    return;
  }

  m_Service.StoreAllocationInfo(command.m_device.Key, command.m_pMemory.Key,
                                *command.m_pMemory.Value, *command.m_pAllocateInfo.Value,
                                s_AllocationState.ExternalMemory, s_AllocationState.Tracking);
  if (!IsMemoryImport(command.m_pAllocateInfo.Value->pNext)) {
    m_Service.ClearMemory(command.m_device.Value, command.m_pMemory.Key,
                          *command.m_pAllocateInfo.Value);
  }
}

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

#ifdef GITS_PLATFORM_LINUX
void MemoryMappingCaptureLayer::Pre(vkFreeMemoryCommand& command) {
  m_Service.RemoveFreedMapping(command.m_memory.Key);
}

void MemoryMappingCaptureLayer::Pre(vkDestroyDeviceCommand& command) {
  m_Service.RemoveDeviceAllocations(command.m_device.Key);
}
#endif

void MemoryMappingCaptureLayer::Post(vkFreeMemoryCommand& command) {
  m_Service.RemoveAllocationInfo(command.m_memory.Key);
}

} // namespace vulkan
} // namespace gits
