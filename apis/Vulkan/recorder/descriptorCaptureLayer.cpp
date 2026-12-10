// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "descriptorCaptureLayer.h"
#include "vulkanHelpers.h"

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

void DescriptorCaptureLayer::ModifyBufferCreateInfo(GITSKey deviceKey,
                                                    VkBufferCreateInfo& createInfo) {
  m_DescriptorBufferService.ModifyBufferCreateInfo(deviceKey, createInfo);
  m_DescriptorHeapService.ModifyBufferCreateInfo(deviceKey, createInfo);
}

void DescriptorCaptureLayer::ModifyImageCreateInfo(GITSKey deviceKey,
                                                   VkImageCreateInfo& createInfo) {
  m_DescriptorBufferService.ModifyImageCreateInfo(deviceKey, createInfo);
  m_DescriptorHeapService.ModifyImageCreateInfo(deviceKey, createInfo);
}

void DescriptorCaptureLayer::PatchMemoryRequirementsInfo(
    GITSKey deviceKey, PointerArgument<VkDeviceBufferMemoryRequirements>& pInfo) {
  if (!pInfo.Value || !pInfo.Value->pCreateInfo) {
    return;
  }

  auto* createInfo = const_cast<VkBufferCreateInfo*>(pInfo.Value->pCreateInfo);
  ModifyBufferCreateInfo(deviceKey, *createInfo);
}

void DescriptorCaptureLayer::PatchMemoryRequirementsInfo(
    GITSKey deviceKey, PointerArgument<VkDeviceImageMemoryRequirements>& pInfo) {
  if (!pInfo.Value || !pInfo.Value->pCreateInfo) {
    return;
  }

  auto* createInfo = const_cast<VkImageCreateInfo*>(pInfo.Value->pCreateInfo);
  ModifyImageCreateInfo(deviceKey, *createInfo);
}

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

void DescriptorCaptureLayer::Pre(vkCreateDeviceCommand& command) {
  if (!command.m_pCreateInfo.Value || !command.m_pDevice.Value) {
    return;
  }

  m_DescriptorBufferService.OnPreCreateDevice(command);
  m_DescriptorHeapService.OnPreCreateDevice(command);
}

void DescriptorCaptureLayer::Post(vkCreateDeviceCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS || !command.m_pDevice.Value ||
      (*command.m_pDevice.Value == VK_NULL_HANDLE) || !command.m_pCreateInfo.Value) {
    return;
  }

  m_DescriptorBufferService.OnPostCreateDevice(command);
  m_DescriptorHeapService.OnPostCreateDevice(command);
}

void DescriptorCaptureLayer::Pre(vkAllocateMemoryCommand& command) {
  if (!command.m_pAllocateInfo.Value || !command.m_pMemory.Value) {
    return;
  }

  m_DescriptorBufferService.OnPreAllocateMemory(command);
  m_DescriptorHeapService.OnPreAllocateMemory(command);
}

void DescriptorCaptureLayer::Post(vkAllocateMemoryCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS || !command.m_pAllocateInfo.Value ||
      !command.m_pMemory.Value) {
    return;
  }

  m_DescriptorBufferService.OnPostAllocateMemory(command);
  m_DescriptorHeapService.OnPostAllocateMemory(command);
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

void DescriptorCaptureLayer::Pre(vkCreateBufferCommand& command) {
  if (!command.m_pCreateInfo.Value) {
    return;
  }

  ModifyBufferCreateInfo(command.m_device.Key, *command.m_pCreateInfo.Value);
}

void DescriptorCaptureLayer::Pre(vkGetDeviceBufferMemoryRequirementsCommand& command) {
  PatchMemoryRequirementsInfo(command.m_device.Key, command.m_pInfo);
}

void DescriptorCaptureLayer::Pre(vkGetDeviceBufferMemoryRequirementsKHRCommand& command) {
  PatchMemoryRequirementsInfo(command.m_device.Key, command.m_pInfo);
}

void DescriptorCaptureLayer::Post(vkCreateBufferCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pCreateInfo.Value ||
      !command.m_pBuffer.Value || (command.m_pBuffer.Value == VK_NULL_HANDLE)) {
    return;
  }

  m_DescriptorBufferService.OnPostCreateBuffer(command);
  m_DescriptorHeapService.OnPostCreateBuffer(command);
}

void DescriptorCaptureLayer::Pre(vkCreateImageCommand& command) {
  if (!command.m_pCreateInfo.Value || !command.m_pImage.Value) {
    return;
  }

  ModifyImageCreateInfo(command.m_device.Key, *command.m_pCreateInfo.Value);
}

void DescriptorCaptureLayer::Post(vkCreateImageCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS) {
    return;
  }

  m_DescriptorBufferService.OnPostCreateImage(command);
  m_DescriptorHeapService.OnPostCreateImage(command);
}

void DescriptorCaptureLayer::Pre(vkGetDeviceImageMemoryRequirementsCommand& command) {
  PatchMemoryRequirementsInfo(command.m_device.Key, command.m_pInfo);
}

void DescriptorCaptureLayer::Pre(vkGetDeviceImageMemoryRequirementsKHRCommand& command) {
  PatchMemoryRequirementsInfo(command.m_device.Key, command.m_pInfo);
}

void DescriptorCaptureLayer::Pre(vkGetDeviceImageSparseMemoryRequirementsCommand& command) {
  PatchMemoryRequirementsInfo(command.m_device.Key, command.m_pInfo);
}

void DescriptorCaptureLayer::Pre(vkGetDeviceImageSparseMemoryRequirementsKHRCommand& command) {
  PatchMemoryRequirementsInfo(command.m_device.Key, command.m_pInfo);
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
