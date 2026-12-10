// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "descriptorBufferCaptureService.h"
#include "descriptorHeapCaptureService.h"
#include "layerAuto.h"

namespace gits {
namespace vulkan {

// Owns descriptor-buffer and descriptor-heap capture services.
class DescriptorCaptureLayer : public Layer {
public:
  explicit DescriptorCaptureLayer(CaptureManager& manager);

  DescriptorBufferCaptureService& GetDescriptorBufferService() {
    return m_DescriptorBufferService;
  }

  DescriptorHeapCaptureService& GetDescriptorHeapService() {
    return m_DescriptorHeapService;
  }

  void Pre(vkCreateSamplerCommand& command) override;
  void Post(vkCreateSamplerCommand& command) override;
  void Pre(vkCreateDeviceCommand& command) override;
  void Post(vkCreateDeviceCommand& command) override;
  void Pre(vkCreateImageViewCommand& command) override;
  void Post(vkCreateImageViewCommand& command) override;
  void Pre(vkCreateBufferCommand& command) override;
  void Post(vkCreateBufferCommand& command) override;
  void Pre(vkGetDeviceBufferMemoryRequirementsCommand& command) override;
  void Pre(vkGetDeviceBufferMemoryRequirementsKHRCommand& command) override;
  void Pre(vkCreateImageCommand& command) override;
  void Post(vkCreateImageCommand& command) override;
  void Pre(vkGetDeviceImageMemoryRequirementsCommand& command) override;
  void Pre(vkGetDeviceImageMemoryRequirementsKHRCommand& command) override;
  void Pre(vkGetDeviceImageSparseMemoryRequirementsCommand& command) override;
  void Pre(vkGetDeviceImageSparseMemoryRequirementsKHRCommand& command) override;
  void Pre(vkCreateAccelerationStructureKHRCommand& command) override;
  void Pre(vkCreateAccelerationStructure2KHRCommand& command) override;
  void Post(vkCreateAccelerationStructureKHRCommand& command) override;
  void Post(vkCreateAccelerationStructure2KHRCommand& command) override;
  void Post(vkRegisterCustomBorderColorEXTCommand& command) override;

private:
  void ModifyBufferCreateInfo(GITSKey deviceKey, VkBufferCreateInfo& createInfo);
  void ModifyImageCreateInfo(GITSKey deviceKey, VkImageCreateInfo& createInfo);
  void PatchMemoryRequirementsInfo(GITSKey deviceKey,
                                   PointerArgument<VkDeviceBufferMemoryRequirements>& pInfo);
  void PatchMemoryRequirementsInfo(GITSKey deviceKey,
                                   PointerArgument<VkDeviceImageMemoryRequirements>& pInfo);

  static thread_local VkSamplerCreateInfo s_SamplerCreateCommandInfo;
  static thread_local VkImageViewCreateInfo s_ImageViewCreateCommandInfo;
  static thread_local VkAccelerationStructureCreateInfoKHR s_AccelerationStructureCreateCommandInfo;
  static thread_local VkAccelerationStructureCreateInfo2KHR
      s_AccelerationStructureCreate2CommandInfo;

  DescriptorBufferCaptureService m_DescriptorBufferService;
  DescriptorHeapCaptureService m_DescriptorHeapService;
};

} // namespace vulkan
} // namespace gits
