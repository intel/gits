// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "rayTracingCaptureService.h"

namespace gits {
namespace vulkan {

class RayTracingCaptureLayer : public Layer {
public:
  explicit RayTracingCaptureLayer(CaptureManager& manager)
      : Layer("RayTracingCapture"), m_Service(manager) {}

  void Post(vkBuildAccelerationStructuresKHRCommand& command) override;
  void Post(vkBuildMicromapsEXTCommand& command) override;
  void Post(vkCopyMemoryToAccelerationStructureKHRCommand& command) override;
  void Post(vkCopyMemoryToMicromapEXTCommand& command) override;
  void Post(vkCreateMicromapEXTCommand& command) override;
  void Pre(vkCreateDeviceCommand& command) override;
  void Post(vkCreateDeviceCommand& command) override;
  void Pre(vkAllocateMemoryCommand& command) override;
  void Post(vkAllocateMemoryCommand& command) override;
  void Pre(vkCreateBufferCommand& command) override;
  void Post(vkCreateBufferCommand& command) override;
  void Pre(vkGetDeviceBufferMemoryRequirementsCommand& command) override;
  void Pre(vkGetDeviceBufferMemoryRequirementsKHRCommand& command) override;
  void Pre(vkCreateRayTracingPipelinesKHRCommand& command) override;
  void Post(vkCreateRayTracingPipelinesKHRCommand& command) override;
  void Post(vkCreateAccelerationStructureKHRCommand& command) override;
  void Post(vkCreateAccelerationStructure2KHRCommand& command) override;

private:
  void PatchMemoryRequirementsInfo(GITSKey deviceKey,
                                   PointerArgument<VkDeviceBufferMemoryRequirements>& pInfo);

  RayTracingCaptureService m_Service;
};

} // namespace vulkan
} // namespace gits
