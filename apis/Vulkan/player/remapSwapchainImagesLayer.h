// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"

#include <cstdint>
#include <vector>

namespace gits {
namespace vulkan {

class PlayerManager;

// Pre patches the present for the remap; Post restores the recorded fields.
class RemapSwapchainImagesLayer : public Layer {
public:
  explicit RemapSwapchainImagesLayer(PlayerManager& manager)
      : Layer("RemapSwapchainImages"), m_Manager(manager) {}

  void Post(vkCreateDeviceCommand& command) override;
  void Pre(vkDestroyDeviceCommand& command) override;
  void Post(vkGetDeviceQueueCommand& command) override;
  void Post(vkGetDeviceQueue2Command& command) override;
  void Pre(vkCreateSwapchainKHRCommand& command) override;
  void Post(vkCreateSwapchainKHRCommand& command) override;
  void Pre(vkDestroySwapchainKHRCommand& command) override;
  void Pre(vkGetSwapchainImagesKHRCommand& command) override;
  void Pre(vkCreateImageCommand& command) override;
  void Pre(vkBindImageMemory2Command& command) override;
  void Pre(vkBindImageMemory2KHRCommand& command) override;
  void Pre(vkQueuePresentKHRCommand& command) override;
  void Post(vkQueuePresentKHRCommand& command) override;
  void Pre(vkReleaseSwapchainImagesKHRCommand& command) override;
  void Post(vkReleaseSwapchainImagesKHRCommand& command) override;
  void Pre(vkReleaseSwapchainImagesEXTCommand& command) override;
  void Post(vkReleaseSwapchainImagesEXTCommand& command) override;

private:
  struct PresentPatch { // Pre snapshot; Post restores recorded fields
    bool Active = false;
    uint32_t SwapchainCount = 0;
    const uint32_t* ImageIndices = nullptr;
    uint32_t WaitSemaphoreCount = 0;
    const VkSemaphore* WaitSemaphores = nullptr;
    std::vector<uint32_t> RealIndices;
    VkSemaphore PresentWaitSemaphore = VK_NULL_HANDLE;
  };

  struct ReleasePatch {
    bool Active = false;
    uint32_t ImageIndexCount = 0;
    const uint32_t* ImageIndices = nullptr;
    std::vector<uint32_t> RealIndices;
  };

  static void AssertNoSwapchainImageAlias(const void* pNext, VkStructureType type);
  static void AssertNoSwapchainImageAliasBinds(bool skip,
                                               uint32_t bindInfoCount,
                                               const VkBindImageMemoryInfo* bindInfos);
  void PreRelease(VkReleaseSwapchainImagesInfoKHR* releaseInfo, bool& skip);
  void PostRelease(VkReleaseSwapchainImagesInfoKHR* releaseInfo);

  PlayerManager& m_Manager;
  bool m_RemapPendingSwapchain = false;
  VkImageUsageFlags m_PendingSwapchainImageUsage = 0;
  VkImageUsageFlags2KHR m_PendingSwapchainRecordedUsage = 0;
  PresentPatch m_PresentPatch;
  ReleasePatch m_ReleasePatch;
};

} // namespace vulkan
} // namespace gits
