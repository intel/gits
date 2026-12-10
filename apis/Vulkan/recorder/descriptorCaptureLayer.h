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
  void Pre(vkCreateImageViewCommand& command) override;
  void Post(vkCreateImageViewCommand& command) override;
  void Post(vkCreateBufferCommand& command) override;
  void Post(vkCreateImageCommand& command) override;
  void Pre(vkCreateAccelerationStructureKHRCommand& command) override;
  void Pre(vkCreateAccelerationStructure2KHRCommand& command) override;
  void Post(vkCreateAccelerationStructureKHRCommand& command) override;
  void Post(vkCreateAccelerationStructure2KHRCommand& command) override;
  void Post(vkRegisterCustomBorderColorEXTCommand& command) override;

private:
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
