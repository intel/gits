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

class MapTrackingService;

class MemoryMappingCaptureLayer : public Layer {
public:
  explicit MemoryMappingCaptureLayer(MapTrackingService& service)
      : Layer("MemoryMappingCapture"), m_Service(service) {}

  void Post(vkMapMemoryCommand& command) override;
  void Post(vkMapMemory2Command& command) override;
  void Post(vkMapMemory2KHRCommand& command) override;
  void Pre(vkUnmapMemoryCommand& command) override;
  void Pre(vkUnmapMemory2Command& command) override;
  void Pre(vkUnmapMemory2KHRCommand& command) override;
  void Pre(vkFlushMappedMemoryRangesCommand& command) override;
  void Post(vkInvalidateMappedMemoryRangesCommand& command) override;
  void Pre(vkQueueSubmitCommand& command) override;
  void Pre(vkQueueSubmit2Command& command) override;
  void Pre(vkQueueSubmit2KHRCommand& command) override;

private:
  MapTrackingService& m_Service;
};

} // namespace vulkan
} // namespace gits
