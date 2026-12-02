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
