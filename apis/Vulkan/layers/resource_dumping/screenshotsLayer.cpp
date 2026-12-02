// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "screenshotsLayer.h"
#include "dispatchTableAuto.h"
#include "dispatchTablesHolder.h"
#include "log.h"
#include "configurator.h"
#include "messageBus.h"

#include <algorithm>
#include <filesystem>
#include <iomanip>
#include <sstream>
#include <memory>
#include <utility>
#include <vector>

namespace gits {
namespace vulkan {

struct PresentInfoCopy {
  bool Restore = false;
  uint32_t WaitSemaphoreCount = 0;
  const VkSemaphore* WaitSemaphores = nullptr;
};

namespace {
// vkQueuePresentKHR wait-semaphore save/restore across this layer's Pre/Post.
thread_local PresentInfoCopy tl_presentInfoCopy;
} // namespace

ScreenshotsLayer::ScreenshotsLayer(DispatchTablesHolder& dispatchTablesHolder)
    : Layer(LAYER_NAME),
      m_DispatchTablesHolder(dispatchTablesHolder),
      m_ScreenshotRange(Configurator::Get().common.shared.screenshots.frames) {
  auto dumpPath = Configurator::Get().common.player.outputDir;
  if (Configurator::IsRecorder()) {
    dumpPath = Configurator::Get().common.recorder.dumpPath / "gitsScreenshots/gitsRecorder";
  } else if (Configurator::IsPlayer() && dumpPath.empty()) {
    dumpPath = Configurator::Get().common.player.streamDir / "gitsScreenshots/gitsPlayer";
  }
  if (!dumpPath.empty() && !std::filesystem::exists(dumpPath)) {
    std::filesystem::create_directories(dumpPath);
  }
  m_DumpPath = std::move(dumpPath);

  if (!Configurator::Get().common.player.captureFrames.empty()) {
    m_ScreenshotRange = Configurator::Get().common.player.captureFrames;
  }

  // Flush pending screenshots before the player destroys its windows (published
  // right after the playback loop, ahead of DestroyAllWindows). Streams that
  // destroy their swapchain already flush via Pre(vkDestroySwapchainKHRCommand),
  // but truncated/one-frame substreams may not; this closes that gap so the
  // final present's screenshot is completed while the swapchain is still valid.
  gits::MessageBus::get().subscribe({PUBLISHER_PLAYER, TOPIC_END},
                                    [this](Topic t, const MessagePtr& m) { Close(); });
}

void ScreenshotsLayer::Close() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  for (auto& [swapchain, info] : m_SwapchainInfos) {
    if (info.Dumper) {
      info.Dumper->Flush();
    }
  }
  for (auto& [device, info] : m_VirtualSwapchainInfos) {
    if (info.Dumper) {
      info.Dumper->Flush();
    }
  }
}

void ScreenshotsLayer::Post(vkCreateDeviceCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS || !command.m_pDevice.Value) {
    return;
  }
  std::lock_guard<std::mutex> lock(m_Mutex);
  m_DeviceToPhysicalDevice[*command.m_pDevice.Value] = command.m_physicalDevice.Value;
}

void ScreenshotsLayer::Post(vkGetDeviceQueueCommand& command) {
  if (command.m_pQueue.Value == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(m_Mutex);
  m_QueueToFamily[*command.m_pQueue.Value] = command.m_queueFamilyIndex.Value;
  m_QueueToDevice[*command.m_pQueue.Value] = command.m_device.Value;
}

void ScreenshotsLayer::Post(vkGetDeviceQueue2Command& command) {
  if (command.m_pQueue.Value == nullptr || command.m_pQueueInfo.Value == nullptr) {
    return;
  }
  std::lock_guard<std::mutex> lock(m_Mutex);
  m_QueueToFamily[*command.m_pQueue.Value] = command.m_pQueueInfo.Value->queueFamilyIndex;
  m_QueueToDevice[*command.m_pQueue.Value] = command.m_device.Value;
}

// Dumpers must release their device objects before the device goes away. Some streams never
// destroy their swapchain.
void ScreenshotsLayer::Pre(vkDestroyDeviceCommand& command) {
  std::vector<std::unique_ptr<SwapchainImagesDumper>> dumpers;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    for (auto it = m_SwapchainInfos.begin(); it != m_SwapchainInfos.end();) {
      if (it->second.Device == command.m_device.Value) {
        dumpers.push_back(std::move(it->second.Dumper));
        it = m_SwapchainInfos.erase(it);
      } else {
        ++it;
      }
    }
    auto virtualIt = m_VirtualSwapchainInfos.find(command.m_device.Value);
    if (virtualIt != m_VirtualSwapchainInfos.end()) {
      dumpers.push_back(std::move(virtualIt->second.Dumper));
      m_VirtualSwapchainInfos.erase(virtualIt);
    }
  }
}

void ScreenshotsLayer::Pre(vkCreateSwapchainKHRCommand& command) {
  if (!Configurator::IsPlayer() || command.m_pCreateInfo.Value == nullptr) {
    return;
  }

  VkSwapchainCreateInfoKHR* createInfo = command.m_pCreateInfo.Value;
  if (createInfo->imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT) {
    return;
  }

  VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    auto it = m_DeviceToPhysicalDevice.find(command.m_device.Value);
    GITS_ASSERT(it != m_DeviceToPhysicalDevice.end(),
                "ScreenshotLayer: physical device is unknown.");
    physicalDevice = it->second;
  }

  auto* dispatchTable = m_DispatchTablesHolder.GetInstanceDispatchTable(physicalDevice);
  GITS_ASSERT(dispatchTable && dispatchTable->vkGetPhysicalDeviceSurfaceCapabilitiesKHR,
              "ScreenshotLayer: surface capabilities are unavailable.");

  VkSurfaceCapabilitiesKHR capabilities{};
  VkResult result = dispatchTable->vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
      physicalDevice, createInfo->surface, &capabilities);
  if (result != VK_SUCCESS) {
    LOG_WARNING << "ScreenshotLayer: surface-capabilities query failed with result " << result
                << ", commandKey = " << command.m_Key;
    return;
  }

  if (!(capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
    LOG_WARNING << "ScreenshotLayer: surface does not support TRANSFER_SRC_BIT. "
                   "Screenshots will be disabled, commandKey = "
                << command.m_Key;
    return;
  }

  createInfo->imageUsage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
}

void ScreenshotsLayer::Post(vkCreateSwapchainKHRCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS) {
    LOG_WARNING << "ScreenshotLayer: vkCreateSwapchainKHRCommand: the call to create swapchain "
                   "failed with return value "
                << command.m_Return.Value;
    return;
  }

  VkSwapchainKHR* swapchainPtr = command.m_pSwapchain.Value;
  GITS_ASSERT(swapchainPtr, "ScreenshotLayer: swapchainPtr is null.");

  VkSwapchainKHR swapchain = *swapchainPtr;
  VkDevice device = command.m_device.Value;
  const VkSwapchainCreateInfoKHR* pCreateInfo = command.m_pCreateInfo.Value;
  GITS_ASSERT(pCreateInfo, "ScreenshotLayer: pCreateInfo is null.");
  if (!(pCreateInfo->imageUsage & VK_IMAGE_USAGE_TRANSFER_SRC_BIT)) {
    LOG_WARNING << "ScreenshotLayer: disabling screenshots because swapchain images do not support "
                   "TRANSFER_SRC_BIT usage, commandKey = "
                << command.m_Key;
    return;
  }

  SwapchainInfo info;
  info.Device = device;
  info.Format = pCreateInfo->imageFormat;
  info.Extent = pCreateInfo->imageExtent;

  auto* deviceDispatchTable = m_DispatchTablesHolder.GetDeviceDispatchTable(device);
  GITS_ASSERT(deviceDispatchTable, "ScreenshotLayer: deviceDispatchTable is null.");

  // Get the device and queue indices under a lock
  VkPhysicalDevice physicalDevice = VK_NULL_HANDLE;
  std::vector<uint32_t> queueFamilyIndices;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    auto physDevIt = m_DeviceToPhysicalDevice.find(device);
    GITS_ASSERT(physDevIt != m_DeviceToPhysicalDevice.end(),
                "ScreenshotLayer: could not find the physicalDevice by device.");
    physicalDevice = physDevIt->second;

    // A swapchain may be presented from more than one queue family
    for (const auto& [queue, queueFamilyIndex] : m_QueueToFamily) {
      if (std::find(queueFamilyIndices.begin(), queueFamilyIndices.end(), queueFamilyIndex) ==
          queueFamilyIndices.end()) {
        queueFamilyIndices.push_back(queueFamilyIndex);
      }
    }
  }

  auto* instanceDispatchTable = m_DispatchTablesHolder.GetInstanceDispatchTable(physicalDevice);
  GITS_ASSERT(instanceDispatchTable, "ScreenshotLayer: instanceDispatchTable is null.");

  uint32_t imageCount = 0;
  deviceDispatchTable->vkGetSwapchainImagesKHR(device, swapchain, &imageCount, nullptr);
  info.Images.resize(imageCount);
  deviceDispatchTable->vkGetSwapchainImagesKHR(device, swapchain, &imageCount, info.Images.data());

  VkPhysicalDeviceMemoryProperties memProperties{};
  instanceDispatchTable->vkGetPhysicalDeviceMemoryProperties(physicalDevice, &memProperties);

  info.Dumper = std::make_unique<SwapchainImagesDumper>(device, *pCreateInfo, memProperties,
                                                        *deviceDispatchTable);
  info.Dumper->AllocateBuffers(queueFamilyIndices);
  info.Dumper->StartWorkerThread();

  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_SwapchainInfos[swapchain] = std::move(info);
  }
}

void ScreenshotsLayer::Pre(vkDestroySwapchainKHRCommand& command) {
  // Extract the dumper under the lock, then let it destruct
  std::unique_ptr<SwapchainImagesDumper> dumper;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    auto it = m_SwapchainInfos.find(command.m_swapchain.Value);
    if (it == m_SwapchainInfos.end()) {
      return;
    }
    dumper = std::move(it->second.Dumper);
    m_SwapchainInfos.erase(it);
  }
}

void ScreenshotsLayer::Pre(vkQueuePresentKHRCommand& command) {
  tl_presentInfoCopy.Restore = false;
  if (IsStateRestoreKey(command.m_Key)) {
    return;
  }
  const unsigned frame = m_CurrentFrame.fetch_add(1) + 1;
  if (!m_ScreenshotRange[frame]) {
    return;
  }

  VkQueue queue = command.m_queue.Value;
  const VkPresentInfoKHR* presentInfo = command.m_pPresentInfo.Value;
  if (!presentInfo) {
    LOG_ERROR << "ScreenshotLayer: command.m_pPresentInfo.Value is null";
    return;
  }

  // Guard the shared maps
  std::lock_guard<std::mutex> lock(m_Mutex);

  auto familyIt = m_QueueToFamily.find(queue);
  if (familyIt == m_QueueToFamily.end()) {
    LOG_ERROR << "ScreenshotLayer: unknown queue family for present queue; cannot dump screenshot "
                 "for frame: "
              << frame;
    return;
  }
  const uint32_t queueFamilyIndex = familyIt->second;

  // Consume the wait semaphores in copy operation
  uint32_t pendingWaitCount = presentInfo->waitSemaphoreCount;
  const VkSemaphore* pendingWaitSemaphores = presentInfo->pWaitSemaphores;
  bool waitSemaphoresConsumed = false;

  bool hasValidSwapchain = false;
  for (uint32_t i = 0; i < presentInfo->swapchainCount; ++i) {
    auto it = m_SwapchainInfos.find(presentInfo->pSwapchains[i]);
    if (it == m_SwapchainInfos.end()) {
      continue;
    }
    hasValidSwapchain = true;
    SwapchainInfo& swapInfo = it->second;
    VkImage image = swapInfo.Images[presentInfo->pImageIndices[i]];

    std::ostringstream outputName;
    outputName << m_DumpPath.string() << "/frame" << std::setw(8) << std::setfill('0') << frame;
    if (presentInfo->swapchainCount > 1) {
      outputName << "_swap" << i;
    }

    const bool submitted = swapInfo.Dumper->SubmitCommandBuffer(
        queue, queueFamilyIndex, image, outputName.str(), pendingWaitCount, pendingWaitSemaphores);
    if (submitted && pendingWaitCount > 0) {
      waitSemaphoresConsumed = true;
      pendingWaitCount = 0;
      pendingWaitSemaphores = nullptr;
    }
  }

  // Avoid waiting on them semaphores twice. Save the originals so Post can
  // restore them for downstream (subcapture/recording) layers.
  if (waitSemaphoresConsumed) {
    tl_presentInfoCopy.WaitSemaphoreCount = command.m_pPresentInfo.Value->waitSemaphoreCount;
    tl_presentInfoCopy.WaitSemaphores = command.m_pPresentInfo.Value->pWaitSemaphores;
    tl_presentInfoCopy.Restore = true;
    command.m_pPresentInfo.Value->waitSemaphoreCount = 0;
    command.m_pPresentInfo.Value->pWaitSemaphores = nullptr;
  }

  if (!hasValidSwapchain) {
    LOG_ERROR << "ScreenshotLayer: no valid swapchain found for frame: " << frame;
  }
}

void ScreenshotsLayer::Post(vkQueuePresentKHRCommand& command) {
  if (tl_presentInfoCopy.Restore && command.m_pPresentInfo.Value) {
    command.m_pPresentInfo.Value->waitSemaphoreCount = tl_presentInfoCopy.WaitSemaphoreCount;
    command.m_pPresentInfo.Value->pWaitSemaphores = tl_presentInfoCopy.WaitSemaphores;
  }
  tl_presentInfoCopy.Restore = false;
}

} // namespace vulkan
} // namespace gits
