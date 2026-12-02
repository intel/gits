// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "orderingRecorder.h"
#include "pNextChainCopy.h"
#include "vulkanHeader2.h"
#include "rayTracingCaptureService.h"
#include "descriptorBufferCaptureService.h"
#include "descriptorHeapCaptureService.h"
#include "mapTrackingService.h"
#include <optional>
#include <vector>

namespace gits {
namespace vulkan {

class CaptureManager;

class CaptureCustomizationLayer : public Layer {
public:
  CaptureCustomizationLayer(CaptureManager& manager, stream::OrderingRecorder& recorder)
      : Layer("CaptureCustomization"),
        m_Manager(manager),
        m_Recorder(recorder),
        m_RayTracingService(manager),
        m_DescriptorBufferService(manager),
        m_DescriptorHeapService(manager) {}

  void Pre(vkCreateInstanceCommand& command) override;
  void Post(vkCreateInstanceCommand& command) override;
  void Post(vkEnumeratePhysicalDevicesCommand& command) override;

  void Pre(vkCreateDeviceCommand& command) override;
  void Post(vkCreateDeviceCommand& command) override;

  void Pre(vkCreateBufferCommand& command) override;
  void Post(vkCreateBufferCommand& command) override;
  void Pre(vkCreateImageCommand& command) override;
  void Post(vkCreateImageCommand& command) override;
  void Pre(vkCreateImageViewCommand& command) override;
  void Post(vkCreateImageViewCommand& command) override;
  void Pre(vkCreateSamplerCommand& command) override;
  void Post(vkCreateSamplerCommand& command) override;
  void Pre(vkCreateAccelerationStructureKHRCommand& command) override;
  void Pre(vkCreateAccelerationStructure2KHRCommand& command) override;

  void Pre(vkGetDeviceBufferMemoryRequirementsCommand& command) override;
  void Pre(vkGetDeviceBufferMemoryRequirementsKHRCommand& command) override;
  void Pre(vkGetDeviceImageMemoryRequirementsCommand& command) override;
  void Pre(vkGetDeviceImageMemoryRequirementsKHRCommand& command) override;
  void Pre(vkGetDeviceImageSparseMemoryRequirementsCommand& command) override;
  void Pre(vkGetDeviceImageSparseMemoryRequirementsKHRCommand& command) override;

  void Post(vkGetPhysicalDeviceMemoryPropertiesCommand& command) override;
  void Post(vkGetPhysicalDeviceMemoryProperties2Command& command) override;
  void Post(vkGetPhysicalDeviceMemoryProperties2KHRCommand& command) override;
  void Pre(vkAllocateMemoryCommand& command) override;
  void Post(vkAllocateMemoryCommand& command) override;
  void Post(vkFreeMemoryCommand& command) override;
  void Post(vkDestroySemaphoreCommand& command) override;
#ifdef VK_USE_PLATFORM_WIN32_KHR
  // Stores exported handles for the recorders of other APIs. See ExternalHandleService.
  void Post(vkGetMemoryWin32HandleKHRCommand& command) override;
  void Post(vkGetSemaphoreWin32HandleKHRCommand& command) override;
#endif
  void Post(vkMapMemoryCommand& command) override;
  void Post(vkMapMemory2Command& command) override;
  void Post(vkMapMemory2KHRCommand& command) override;
  void Pre(vkUnmapMemoryCommand& command) override;
  void Pre(vkUnmapMemory2Command& command) override;
  void Pre(vkUnmapMemory2KHRCommand& command) override;
  void Pre(vkQueueSubmitCommand& command) override;
  void Pre(vkQueueSubmit2Command& command) override;
  void Pre(vkQueueSubmit2KHRCommand& command) override;
  void Pre(vkFlushMappedMemoryRangesCommand& command) override;
  void Post(vkInvalidateMappedMemoryRangesCommand& command) override;
  void Post(vkWaitForFencesCommand& command) override;
  void Post(vkGetFenceStatusCommand& command) override;
  void Post(vkQueueWaitIdleCommand& command) override;
  void Post(vkDeviceWaitIdleCommand& command) override;
  void Post(vkWaitSemaphoresCommand& command) override;
  void Post(vkWaitSemaphoresKHRCommand& command) override;
  void Post(vkGetSemaphoreCounterValueCommand& command) override;
  void Post(vkGetSemaphoreCounterValueKHRCommand& command) override;
  void Post(vkGetEventStatusCommand& command) override;

  void Post(vkCreateAccelerationStructureKHRCommand& command) override;
  void Post(vkCreateAccelerationStructure2KHRCommand& command) override;
  void Post(vkRegisterCustomBorderColorEXTCommand& command) override;
  void Post(vkCreateMicromapEXTCommand& command) override;
  void Pre(vkCreateRayTracingPipelinesKHRCommand& command) override;
  void Post(vkCreateRayTracingPipelinesKHRCommand& command) override;

private:
  void ModifyBufferCreateInfo(GITSKey deviceKey, VkBufferCreateInfo& createInfo);
  void ModifyImageCreateInfo(GITSKey deviceKey, VkImageCreateInfo& createInfo);
  // The queried create info has to match the one GITS creates the resource with
  void PatchMemoryRequirementsInfo(GITSKey deviceKey,
                                   PointerArgument<VkDeviceBufferMemoryRequirements>& pInfo);
  void PatchMemoryRequirementsInfo(GITSKey deviceKey,
                                   PointerArgument<VkDeviceImageMemoryRequirements>& pInfo);

  struct AllocateInfo {
    // Pointer to the original data
    VkMemoryAllocateInfo* AllocateInfoPtr{nullptr};
    // Local copy of the data
    VkMemoryAllocateInfo AllocateInfoModified{};

    void* ExternalMemory{nullptr};
    // Owned per-thread to avoid shared state race between concurrent vkAllocateMemory calls
    std::optional<VkImportMemoryHostPointerInfoEXT> HostPointerInfo;
    // Decided in Pre and reused in Post so both halves agree on how this allocation is tracked
    MemoryTracking Tracking{MemoryTracking::Default};

    AllocateInfo() = default;
    AllocateInfo(VkMemoryAllocateInfo* p) {
      this->AllocateInfoPtr = p;
      this->AllocateInfoModified = *p;
    }
  };

  struct DeviceCreateInfo {
    // Pointer to the original data, set only when the create info is modified
    VkDeviceCreateInfo* CreateInfoPtr{nullptr};
    VkDeviceCreateInfo CreateInfoModified{};
    std::vector<const char*> Extensions;
    std::optional<VkDeviceSize> HostPointerImportAlignment;
  };

  // A copy of a buffer create info, with its pNext chain copied up to the
  // VkBufferUsageFlags2CreateInfo, so the usage can be extended without writing to application
  // memory. The rest of the chain is the application's. A structure unknown to GITS before the
  // usage cannot be copied, which fails the recording.
  struct BufferCreateInfoCopy {
    VkBufferCreateInfo CreateInfo{};
    PNextChainCopy PNext;
  };
  static void CopyBufferCreateInfo(const VkBufferCreateInfo& createInfo,
                                   BufferCreateInfoCopy& copy);

  static thread_local AllocateInfo s_AllocateInfo;
  static thread_local DeviceCreateInfo s_DeviceCreateInfo;
  static thread_local BufferCreateInfoCopy s_CreateBufferInfo;
  static thread_local VkDeviceBufferMemoryRequirements s_BufferMemoryRequirementsInfo;
  static thread_local BufferCreateInfoCopy s_BufferCreateInfo;
  static thread_local VkDeviceImageMemoryRequirements s_ImageMemoryRequirementsInfo;
  static thread_local VkImageCreateInfo s_ImageCreateInfo;

  static thread_local VkImageCreateInfo s_ImageCreateCommandInfo;
  static thread_local VkImageViewCreateInfo s_ImageViewCreateCommandInfo;
  static thread_local VkSamplerCreateInfo s_SamplerCreateCommandInfo;
  static thread_local VkAccelerationStructureCreateInfoKHR s_AccelerationStructureCreateCommandInfo;
  static thread_local VkAccelerationStructureCreateInfo2KHR
      s_AccelerationStructureCreate2CommandInfo;

  CaptureManager& m_Manager;
  stream::OrderingRecorder& m_Recorder;
  RayTracingCaptureService m_RayTracingService;
  DescriptorBufferCaptureService m_DescriptorBufferService;
  DescriptorHeapCaptureService m_DescriptorHeapService;
}; // class CaptureCustomizationLayer

} // namespace vulkan
} // namespace gits
