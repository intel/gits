// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "remapSwapchainImagesLayer.h"
#include "playerManager.h"
#include "vulkanHelpers.h"

#include <algorithm>

namespace gits {
namespace vulkan {

void RemapSwapchainImagesLayer::AssertNoSwapchainImageAlias(const void* pNext,
                                                            VkStructureType type) {
  GITS_ASSERT(getPNextStructure(pNext, type) == nullptr,
              "RemapSwapchainImages: swapchain image aliases are not supported; disable "
              "RemapSwapchainImages to use swapchain rewinds.");
}

void RemapSwapchainImagesLayer::AssertNoSwapchainImageAliasBinds(
    bool skip, uint32_t bindInfoCount, const VkBindImageMemoryInfo* bindInfos) {
  if (skip || bindInfos == nullptr) {
    return;
  }
  for (uint32_t i = 0; i < bindInfoCount; ++i) {
    AssertNoSwapchainImageAlias(bindInfos[i].pNext,
                                VK_STRUCTURE_TYPE_BIND_IMAGE_MEMORY_SWAPCHAIN_INFO_KHR);
  }
}

void RemapSwapchainImagesLayer::Post(vkCreateDeviceCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS && command.m_pDevice.Value &&
      command.m_pCreateInfo.Value) {
    m_Manager.GetRemapSwapchainImagesService().TrackDevice(
        *command.m_pDevice.Value, command.m_physicalDevice.Value, *command.m_pCreateInfo.Value);
  }
}

void RemapSwapchainImagesLayer::Pre(vkDestroyDeviceCommand& command) {
  m_Manager.GetRemapSwapchainImagesService().UntrackDevice(command.m_device.Value);
}

void RemapSwapchainImagesLayer::Post(vkGetDeviceQueueCommand& command) {
  if (command.m_pQueue.Value && *command.m_pQueue.Value) {
    m_Manager.GetRemapSwapchainImagesService().TrackQueue(
        command.m_device.Value, *command.m_pQueue.Value, command.m_queueFamilyIndex.Value);
  }
}

void RemapSwapchainImagesLayer::Post(vkGetDeviceQueue2Command& command) {
  if (command.m_pQueue.Value && *command.m_pQueue.Value && command.m_pQueueInfo.Value) {
    m_Manager.GetRemapSwapchainImagesService().TrackQueue(
        command.m_device.Value, *command.m_pQueue.Value,
        command.m_pQueueInfo.Value->queueFamilyIndex);
  }
}

void RemapSwapchainImagesLayer::Pre(vkCreateSwapchainKHRCommand& command) {
  m_RemapPendingSwapchain = false;
  VkSwapchainCreateInfoKHR* createInfo = command.m_pCreateInfo.Value;
  if (createInfo == nullptr) {
    return;
  }
  m_PendingSwapchainImageUsage = createInfo->imageUsage;
  m_RemapPendingSwapchain = m_Manager.GetRemapSwapchainImagesService().PrepareSwapchainCreation(
      command.m_device.Value, *createInfo, m_PendingSwapchainRecordedUsage);
}

void RemapSwapchainImagesLayer::Post(vkCreateSwapchainKHRCommand& command) {
  VkSwapchainCreateInfoKHR* createInfo = command.m_pCreateInfo.Value;
  if (!m_RemapPendingSwapchain || createInfo == nullptr) {
    return;
  }
  if (command.m_Return.Value == VK_SUCCESS && command.m_pSwapchain.Value != nullptr) {
    m_Manager.GetRemapSwapchainImagesService().OnSwapchainCreated(
        command.m_device.Value, *command.m_pSwapchain.Value, *createInfo,
        m_PendingSwapchainRecordedUsage);
  }
  // Clear only the bit the remap added; later Pre layers may have added their own.
  if (!(m_PendingSwapchainImageUsage & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
    createInfo->imageUsage &= ~VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  }
  auto* usage2 = static_cast<VkImageUsageFlags2CreateInfoKHR*>(const_cast<void*>(
      getPNextStructure(createInfo->pNext, VK_STRUCTURE_TYPE_IMAGE_USAGE_FLAGS_2_CREATE_INFO_KHR)));
  if (usage2 != nullptr &&
      !(m_PendingSwapchainRecordedUsage & VK_IMAGE_USAGE_2_TRANSFER_DST_BIT_KHR)) {
    usage2->usage &= ~VK_IMAGE_USAGE_2_TRANSFER_DST_BIT_KHR;
  }
}

void RemapSwapchainImagesLayer::Pre(vkDestroySwapchainKHRCommand& command) {
  m_Manager.GetRemapSwapchainImagesService().OnSwapchainDestroyed(command.m_swapchain.Value);
}

void RemapSwapchainImagesLayer::Pre(vkGetSwapchainImagesKHRCommand& command) {
  auto& service = m_Manager.GetRemapSwapchainImagesService();
  if (service.IsTracked(command.m_swapchain.Value)) {
    service.GetSwapchainImages(command);
  }
}

void RemapSwapchainImagesLayer::Pre(vkCreateImageCommand& command) {
  const VkImageCreateInfo* createInfo = command.m_pCreateInfo.Value;
  if (createInfo == nullptr) {
    return;
  }
  AssertNoSwapchainImageAlias(createInfo->pNext, VK_STRUCTURE_TYPE_IMAGE_SWAPCHAIN_CREATE_INFO_KHR);
}

void RemapSwapchainImagesLayer::Pre(vkBindImageMemory2Command& command) {
  AssertNoSwapchainImageAliasBinds(command.m_Skip, command.m_bindInfoCount.Value,
                                   command.m_pBindInfos.Value);
}

void RemapSwapchainImagesLayer::Pre(vkBindImageMemory2KHRCommand& command) {
  AssertNoSwapchainImageAliasBinds(command.m_Skip, command.m_bindInfoCount.Value,
                                   command.m_pBindInfos.Value);
}

void RemapSwapchainImagesLayer::Pre(vkQueuePresentKHRCommand& command) {
  m_PresentPatch.Active = false;
  VkPresentInfoKHR* presentInfo = command.m_pPresentInfo.Value;
  if (command.m_Skip || presentInfo == nullptr) {
    return;
  }
  auto& service = m_Manager.GetRemapSwapchainImagesService();
  const bool anyTracked =
      std::any_of(presentInfo->pSwapchains, presentInfo->pSwapchains + presentInfo->swapchainCount,
                  [&](VkSwapchainKHR swapchain) { return service.IsTracked(swapchain); });
  if (!anyTracked) {
    return;
  }

  auto& patch = m_PresentPatch;
  patch.Active = true;
  patch.SwapchainCount = presentInfo->swapchainCount;
  patch.ImageIndices = presentInfo->pImageIndices;
  patch.WaitSemaphoreCount = presentInfo->waitSemaphoreCount;
  patch.WaitSemaphores = presentInfo->pWaitSemaphores;
  if (!service.PreparePresent(command.m_queue.Value, *presentInfo, patch.RealIndices,
                              patch.PresentWaitSemaphore)) {
    presentInfo->swapchainCount = 0;
    presentInfo->waitSemaphoreCount = 0;
    presentInfo->pWaitSemaphores = nullptr;
    command.m_Return.Value = VK_ERROR_OUT_OF_DATE_KHR;
    command.m_Skip = true;
    return;
  }
  presentInfo->pImageIndices = patch.RealIndices.data();
  presentInfo->waitSemaphoreCount = 1;
  presentInfo->pWaitSemaphores = &patch.PresentWaitSemaphore;
}

void RemapSwapchainImagesLayer::Post(vkQueuePresentKHRCommand& command) {
  auto& patch = m_PresentPatch;
  VkPresentInfoKHR* presentInfo = command.m_pPresentInfo.Value;
  if (!patch.Active || presentInfo == nullptr) {
    return;
  }
  // A present that fails to enqueue leaves CopyComplete signaled and the real images acquired.
  GITS_ASSERT(command.m_Return.Value != VK_ERROR_OUT_OF_HOST_MEMORY &&
                  command.m_Return.Value != VK_ERROR_OUT_OF_DEVICE_MEMORY,
              "RemapSwapchainImagesLayer: the remapped present failed with an out-of-memory "
              "error and cannot be recovered; disable RemapSwapchainImages to use swapchain "
              "rewinds.");
  patch.Active = false;
  presentInfo->swapchainCount = patch.SwapchainCount;
  presentInfo->pImageIndices = patch.ImageIndices;
  presentInfo->waitSemaphoreCount = patch.WaitSemaphoreCount;
  presentInfo->pWaitSemaphores = patch.WaitSemaphores;
}

void RemapSwapchainImagesLayer::PreRelease(VkReleaseSwapchainImagesInfoKHR* releaseInfo,
                                           bool& skip) {
  m_ReleasePatch.Active = false;
  auto& service = m_Manager.GetRemapSwapchainImagesService();
  if (skip || releaseInfo == nullptr || !service.IsTracked(releaseInfo->swapchain)) {
    return;
  }
  auto& patch = m_ReleasePatch;
  patch.Active = true;
  patch.ImageIndexCount = releaseInfo->imageIndexCount;
  patch.ImageIndices = releaseInfo->pImageIndices;
  service.ReleaseImages(*releaseInfo, patch.RealIndices);
  releaseInfo->imageIndexCount = static_cast<uint32_t>(patch.RealIndices.size());
  releaseInfo->pImageIndices = patch.RealIndices.data();
  skip = patch.RealIndices.empty();
}

void RemapSwapchainImagesLayer::PostRelease(VkReleaseSwapchainImagesInfoKHR* releaseInfo) {
  auto& patch = m_ReleasePatch;
  if (!patch.Active || releaseInfo == nullptr) {
    return;
  }
  patch.Active = false;
  releaseInfo->imageIndexCount = patch.ImageIndexCount;
  releaseInfo->pImageIndices = patch.ImageIndices;
}

void RemapSwapchainImagesLayer::Pre(vkReleaseSwapchainImagesKHRCommand& command) {
  PreRelease(command.m_pReleaseInfo.Value, command.m_Skip);
}

void RemapSwapchainImagesLayer::Post(vkReleaseSwapchainImagesKHRCommand& command) {
  PostRelease(command.m_pReleaseInfo.Value);
}

void RemapSwapchainImagesLayer::Pre(vkReleaseSwapchainImagesEXTCommand& command) {
  PreRelease(command.m_pReleaseInfo.Value, command.m_Skip);
}

void RemapSwapchainImagesLayer::Post(vkReleaseSwapchainImagesEXTCommand& command) {
  PostRelease(command.m_pReleaseInfo.Value);
}

} // namespace vulkan
} // namespace gits
