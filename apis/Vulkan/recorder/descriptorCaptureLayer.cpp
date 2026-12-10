// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "descriptorCaptureLayer.h"

namespace gits {
namespace vulkan {

thread_local VkSamplerCreateInfo DescriptorCaptureLayer::s_SamplerCreateCommandInfo;
thread_local VkImageViewCreateInfo DescriptorCaptureLayer::s_ImageViewCreateCommandInfo;
thread_local VkAccelerationStructureCreateInfoKHR
    DescriptorCaptureLayer::s_AccelerationStructureCreateCommandInfo;
thread_local VkAccelerationStructureCreateInfo2KHR
    DescriptorCaptureLayer::s_AccelerationStructureCreate2CommandInfo;

DescriptorCaptureLayer::DescriptorCaptureLayer(CaptureManager& manager)
    : Layer("DescriptorCapture"),
      m_DescriptorBufferService(manager),
      m_DescriptorHeapService(manager) {}

void DescriptorCaptureLayer::Pre(vkCreateSamplerCommand& command) {
  if (!command.m_pCreateInfo.Value) {
    return;
  }

  // Sampler create infos may be reused, so apply recorder modifications to a local copy.
  s_SamplerCreateCommandInfo = *command.m_pCreateInfo.Value;
  command.m_pCreateInfo.Value = &s_SamplerCreateCommandInfo;

  m_DescriptorBufferService.ModifySamplerCreateInfo(command.m_device.Key,
                                                    s_SamplerCreateCommandInfo);
}

void DescriptorCaptureLayer::Post(vkCreateSamplerCommand& command) {
  m_DescriptorBufferService.OnPostCreateSampler(command);
}

void DescriptorCaptureLayer::Pre(vkCreateImageViewCommand& command) {
  if (!command.m_pCreateInfo.Value || !command.m_pView.Value) {
    return;
  }

  s_ImageViewCreateCommandInfo = *command.m_pCreateInfo.Value;
  command.m_pCreateInfo.Value = &s_ImageViewCreateCommandInfo;
  m_DescriptorBufferService.ModifyImageViewCreateInfo(command.m_device.Key,
                                                      s_ImageViewCreateCommandInfo);
}

void DescriptorCaptureLayer::Post(vkCreateImageViewCommand& command) {
  m_DescriptorBufferService.OnPostCreateImageView(command);
}

void DescriptorCaptureLayer::Post(vkCreateBufferCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pCreateInfo.Value ||
      !command.m_pBuffer.Value || (command.m_pBuffer.Value == VK_NULL_HANDLE)) {
    return;
  }

  m_DescriptorBufferService.OnPostCreateBuffer(command);
  m_DescriptorHeapService.OnPostCreateBuffer(command);
}

void DescriptorCaptureLayer::Post(vkCreateImageCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS) {
    return;
  }

  m_DescriptorBufferService.OnPostCreateImage(command);
  m_DescriptorHeapService.OnPostCreateImage(command);
}

void DescriptorCaptureLayer::Pre(vkCreateAccelerationStructureKHRCommand& command) {
  if (!command.m_pCreateInfo.Value) {
    return;
  }

  s_AccelerationStructureCreateCommandInfo = *command.m_pCreateInfo.Value;
  command.m_pCreateInfo.Value = &s_AccelerationStructureCreateCommandInfo;
  m_DescriptorBufferService.ModifyAccelerationStructureCreateInfo(
      command.m_device.Key, s_AccelerationStructureCreateCommandInfo);
}

void DescriptorCaptureLayer::Pre(vkCreateAccelerationStructure2KHRCommand& command) {
  if (!command.m_pCreateInfo.Value) {
    return;
  }

  s_AccelerationStructureCreate2CommandInfo = *command.m_pCreateInfo.Value;
  command.m_pCreateInfo.Value = &s_AccelerationStructureCreate2CommandInfo;
  m_DescriptorBufferService.ModifyAccelerationStructureCreateInfo(
      command.m_device.Key, s_AccelerationStructureCreate2CommandInfo);
}

void DescriptorCaptureLayer::Post(vkCreateAccelerationStructureKHRCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pCreateInfo.Value ||
      !command.m_pAccelerationStructure.Value ||
      (*command.m_pAccelerationStructure.Value == VK_NULL_HANDLE)) {
    return;
  }

  m_DescriptorBufferService.OnPostCreateAccelerationStructureKHR(command);
}

void DescriptorCaptureLayer::Post(vkCreateAccelerationStructure2KHRCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pCreateInfo.Value ||
      !command.m_pAccelerationStructure.Value ||
      (*command.m_pAccelerationStructure.Value == VK_NULL_HANDLE)) {
    return;
  }

  m_DescriptorBufferService.OnPostCreateAccelerationStructure2KHR(command);
}

void DescriptorCaptureLayer::Post(vkRegisterCustomBorderColorEXTCommand& command) {
  m_DescriptorHeapService.OnPostRegisterCustomBorderColor(command);
}

} // namespace vulkan
} // namespace gits
