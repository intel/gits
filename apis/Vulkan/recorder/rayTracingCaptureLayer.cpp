// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "rayTracingCaptureLayer.h"
#include "log.h"
#include "tools_lite.h"

#include <string>

namespace gits {
namespace vulkan {

namespace {
// These commands read their inputs through a VkDeviceOrHostAddress host pointer. A mapped-memory
// update can restore the bytes - it is addressed by memory key and offset - but nothing relocates
// the pointer, so the command is unusable on replay however the inputs were stored. Say so while
// the application is still running rather than on the user's first replay attempt.
std::string GetUnreplayableHostInputMessage(const char* commandName) {
  return "The application called " + std::string(commandName) +
         ", a host-side build or deserialization. It reads its inputs through a "
         "VkDeviceOrHostAddress host pointer, a capture-process address that nothing relocates "
         "for replay, so the player has to skip the command even where the stream carries the "
         "input bytes. Use the device-side vkCmd* variant if the application can be configured to.";
}
} // namespace

void RayTracingCaptureLayer::Post(vkBuildAccelerationStructuresKHRCommand& command) {
  CALL_ONCE[] {
    LOG_ERROR << GetUnreplayableHostInputMessage("vkBuildAccelerationStructuresKHR");
  };
}

void RayTracingCaptureLayer::Post(vkBuildMicromapsEXTCommand& command) {
  CALL_ONCE[] {
    LOG_ERROR << GetUnreplayableHostInputMessage("vkBuildMicromapsEXT");
  };
}

void RayTracingCaptureLayer::Post(vkCopyMemoryToAccelerationStructureKHRCommand& command) {
  CALL_ONCE[] {
    LOG_ERROR << GetUnreplayableHostInputMessage("vkCopyMemoryToAccelerationStructureKHR");
  };
}

void RayTracingCaptureLayer::Post(vkCopyMemoryToMicromapEXTCommand& command) {
  CALL_ONCE[] {
    LOG_ERROR << GetUnreplayableHostInputMessage("vkCopyMemoryToMicromapEXT");
  };
}

void RayTracingCaptureLayer::Post(vkCreateMicromapEXTCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pCreateInfo.Value ||
      !command.m_pMicromap.Value || (*command.m_pMicromap.Value == VK_NULL_HANDLE)) {
    return;
  }

  m_Service.OnPostCreateMicromapEXT(command);
}

void RayTracingCaptureLayer::Pre(vkCreateDeviceCommand& command) {
  if (!command.m_pCreateInfo.Value || !command.m_pDevice.Value) {
    return;
  }

  m_Service.OnPreCreateDevice(command);
}

void RayTracingCaptureLayer::Post(vkCreateDeviceCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS || !command.m_pDevice.Value ||
      (*command.m_pDevice.Value == VK_NULL_HANDLE) || !command.m_pCreateInfo.Value) {
    return;
  }

  m_Service.OnPostCreateDevice(command);
}

void RayTracingCaptureLayer::Pre(vkAllocateMemoryCommand& command) {
  if (!command.m_pAllocateInfo.Value || !command.m_pMemory.Value) {
    return;
  }

  m_Service.OnPreAllocateMemory(command);
}

void RayTracingCaptureLayer::Post(vkAllocateMemoryCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS || !command.m_pAllocateInfo.Value ||
      !command.m_pMemory.Value) {
    return;
  }

  m_Service.OnPostAllocateMemory(command);
}

void RayTracingCaptureLayer::PatchMemoryRequirementsInfo(
    GITSKey deviceKey, PointerArgument<VkDeviceBufferMemoryRequirements>& pInfo) {
  if (!pInfo.Value || !pInfo.Value->pCreateInfo) {
    return;
  }

  auto* createInfo = const_cast<VkBufferCreateInfo*>(pInfo.Value->pCreateInfo);
  m_Service.ModifyBufferCreateInfo(deviceKey, *createInfo);
}

void RayTracingCaptureLayer::Pre(vkCreateBufferCommand& command) {
  if (!command.m_pCreateInfo.Value) {
    return;
  }

  m_Service.ModifyBufferCreateInfo(command.m_device.Key, *command.m_pCreateInfo.Value);
}

void RayTracingCaptureLayer::Pre(vkGetDeviceBufferMemoryRequirementsCommand& command) {
  PatchMemoryRequirementsInfo(command.m_device.Key, command.m_pInfo);
}

void RayTracingCaptureLayer::Pre(vkGetDeviceBufferMemoryRequirementsKHRCommand& command) {
  PatchMemoryRequirementsInfo(command.m_device.Key, command.m_pInfo);
}

void RayTracingCaptureLayer::Post(vkCreateBufferCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pCreateInfo.Value ||
      !command.m_pBuffer.Value || (command.m_pBuffer.Value == VK_NULL_HANDLE)) {
    return;
  }

  m_Service.OnPostCreateBuffer(command);
}

void RayTracingCaptureLayer::Pre(vkCreateRayTracingPipelinesKHRCommand& command) {
  if (!command.m_createInfoCount.Value || !command.m_pCreateInfos.Value) {
    return;
  }

  m_Service.OnPreCreateRayTracingPipelinesKHR(command);
}

void RayTracingCaptureLayer::Post(vkCreateRayTracingPipelinesKHRCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_createInfoCount.Value ||
      !command.m_pCreateInfos.Value || !command.m_pPipelines.Value) {
    return;
  }

  m_Service.OnPostCreateRayTracingPipelinesKHR(command);
}

void RayTracingCaptureLayer::Post(vkCreateAccelerationStructureKHRCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pCreateInfo.Value ||
      !command.m_pAccelerationStructure.Value ||
      (*command.m_pAccelerationStructure.Value == VK_NULL_HANDLE)) {
    return;
  }

  m_Service.OnPostCreateAccelerationStructureKHR(command);
}

void RayTracingCaptureLayer::Post(vkCreateAccelerationStructure2KHRCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pCreateInfo.Value ||
      !command.m_pAccelerationStructure.Value ||
      (*command.m_pAccelerationStructure.Value == VK_NULL_HANDLE)) {
    return;
  }

  m_Service.OnPostCreateAccelerationStructure2KHR(command);
}

} // namespace vulkan
} // namespace gits
