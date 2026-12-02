// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"

namespace gits {
namespace vulkan {

class RayTracingCaptureLayer : public Layer {
public:
  RayTracingCaptureLayer() : Layer("RayTracingCapture") {}

  void Post(vkBuildAccelerationStructuresKHRCommand& command) override;
  void Post(vkBuildMicromapsEXTCommand& command) override;
  void Post(vkCopyMemoryToAccelerationStructureKHRCommand& command) override;
  void Post(vkCopyMemoryToMicromapEXTCommand& command) override;
};

} // namespace vulkan
} // namespace gits
