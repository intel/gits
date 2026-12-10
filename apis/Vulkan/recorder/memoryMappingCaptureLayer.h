// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"

#include <optional>
#include <vector>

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
  void Post(vkWaitForFencesCommand& command) override;
  void Post(vkGetFenceStatusCommand& command) override;
  void Post(vkQueueWaitIdleCommand& command) override;
  void Post(vkDeviceWaitIdleCommand& command) override;
  void Post(vkWaitSemaphoresCommand& command) override;
  void Post(vkWaitSemaphoresKHRCommand& command) override;
  void Post(vkGetSemaphoreCounterValueCommand& command) override;
  void Post(vkGetSemaphoreCounterValueKHRCommand& command) override;
  void Post(vkGetEventStatusCommand& command) override;
  void Post(vkGetPhysicalDeviceMemoryPropertiesCommand& command) override;
  void Post(vkGetPhysicalDeviceMemoryProperties2Command& command) override;
  void Post(vkGetPhysicalDeviceMemoryProperties2KHRCommand& command) override;
  void Post(vkCreateInstanceCommand& command) override;
  void Post(vkEnumeratePhysicalDevicesCommand& command) override;
  void Post(vkFreeMemoryCommand& command) override;
  void Pre(vkCreateDeviceCommand& command) override;
  void Post(vkCreateDeviceCommand& command) override;

private:
  struct DeviceCreateInfo {
    // Pointer to the original data, set only when the create info is modified
    VkDeviceCreateInfo* CreateInfoPtr{nullptr};
    VkDeviceCreateInfo CreateInfoModified{};
    std::vector<const char*> Extensions;
    std::optional<VkDeviceSize> HostPointerImportAlignment;
  };

  static thread_local DeviceCreateInfo s_DeviceCreateInfo;

  MapTrackingService& m_Service;
};

} // namespace vulkan
} // namespace gits
