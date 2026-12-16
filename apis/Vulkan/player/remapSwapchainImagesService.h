// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "vulkanHeader2.h"
#include "commandsAuto.h"

#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gits {
namespace vulkan {

class PlayerManager;

// Replaces swapchain images with player-owned images copied to the real ones on the present
// queue. Shared, protected, and non-TRANSFER_DST swapchains, and those with a present family
// that cannot copy them, stay on rewinds. Unguarded: swapchain commands run on the main thread.
class RemapSwapchainImagesService {
public:
  explicit RemapSwapchainImagesService(PlayerManager& manager);

  static bool IsEnabled();

  void TrackDevice(VkDevice device,
                   VkPhysicalDevice physicalDevice,
                   const VkDeviceCreateInfo& createInfo);
  void UntrackDevice(VkDevice device); // also destroys tracked swapchains
  void TrackQueue(VkDevice device, VkQueue queue, uint32_t queueFamilyIndex);
  bool IsTracked(VkSwapchainKHR swapchain) const;

  // Adds TRANSFER_DST and returns the usage before it. false: createInfo untouched (rewinds).
  bool PrepareSwapchainCreation(VkDevice device,
                                VkSwapchainCreateInfoKHR& createInfo,
                                VkImageUsageFlags2KHR& recordedUsage);
  void OnSwapchainCreated(VkDevice device,
                          VkSwapchainKHR swapchain,
                          const VkSwapchainCreateInfoKHR& createInfo,
                          VkImageUsageFlags2KHR recordedUsage);
  void OnSwapchainDestroyed(VkSwapchainKHR swapchain);

  void GetSwapchainImages(vkGetSwapchainImagesKHRCommand& command);

  void AcquireNextImage(vkAcquireNextImageKHRCommand& command);
  void AcquireNextImage2(vkAcquireNextImage2KHRCommand& command);

  // Copies presented images to the real ones; the present then waits on presentWaitSemaphore.
  // false: skip the present (an image was not acquired; waits consumed, fences signaled).
  bool PreparePresent(VkQueue queue,
                      const VkPresentInfoKHR& presentInfo,
                      std::vector<uint32_t>& realIndices,
                      VkSemaphore& presentWaitSemaphore);

  void ReleaseImages(const VkReleaseSwapchainImagesInfoKHR& releaseInfo,
                     std::vector<uint32_t>& realIndices);

private:
  struct VirtualImage {
    VkImage Image{VK_NULL_HANDLE};
    VkDeviceMemory Memory{VK_NULL_HANDLE};
    uint32_t AcquiredRealIndex{UINT32_MAX};
    // Wait for its CopyDone before reuse.
    uint32_t LastCopyRealIndex{UINT32_MAX};
  };

  struct RealImage {
    VkImage Image{VK_NULL_HANDLE};
    VkFence CopyDone{VK_NULL_HANDLE};
    VkSemaphore CopyComplete{VK_NULL_HANDLE}; // present waits on this
  };

  struct CopyCmdData {
    VkCommandPool CommandPool{VK_NULL_HANDLE};
    std::vector<VkCommandBuffer> CommandBuffers; // indexed by real image
  };

  struct SwapchainState {
    VkDevice Device{VK_NULL_HANDLE};
    VkSwapchainKHR Handle{VK_NULL_HANDLE};
    VkSwapchainCreateInfoKHR CreateInfo{};
    VkImageUsageFlags2KHR RecordedUsage{};
    bool HasUsageFlags2{false};
    // Waited idle before destroy.
    VkQueue LastPresentQueue{VK_NULL_HANDLE};
    // Real image count - surface minImageCount + 1.
    uint32_t MaxAcquiredImages{UINT32_MAX};
    std::vector<uint32_t> QueueFamilyIndices;
    std::vector<VkFormat> ViewFormats;
    std::vector<VirtualImage> VirtualImages;
    std::vector<RealImage> RealImages;
    std::unordered_map<uint32_t, CopyCmdData> CopyCmdDataByFamily;
  };

  struct PresentCopy {
    SwapchainState* State{nullptr};
    VirtualImage* Source{nullptr};
    RealImage* Destination{nullptr};
    uint32_t RealIndex{UINT32_MAX};
  };

  void CreateVirtualImages(SwapchainState& state, uint32_t imageCount);
  // For every enabled family that can present to the surface.
  void CreateCopyCommandResources(SwapchainState& state);
  void DestroySwapchainState(SwapchainState& state);
  // Asserts if the stream already holds every image the driver lets it acquire.
  void AssertCanAcquire(VkSwapchainKHR swapchain) const;
  void FinishAcquire(VkSwapchainKHR swapchain,
                     uint32_t recordedIndex,
                     VkResult result,
                     uint32_t realIndex);
  // Signal acquire semaphore/fence after a failed remapped acquire.
  void SignalAcquireSync(VkDevice device, VkSemaphore semaphore, VkFence fence);
  VirtualImage* FindAcquiredImage(SwapchainState& state, uint32_t recordedIndex);
  VkCommandBuffer GetCommandBuffer(SwapchainState& state,
                                   uint32_t realIndex,
                                   uint32_t queueFamilyIndex) const;
  void RecordCopy(SwapchainState& state,
                  VkCommandBuffer commandBuffer,
                  VirtualImage& source,
                  VkImage realImage);
  void ConsumeWaitSemaphores(VkQueue queue, const VkPresentInfoKHR& presentInfo);
  void SignalPresentFences(VkQueue queue, const VkPresentInfoKHR& presentInfo);
  // Consumes the app waits, signals every present fence and reports OUT_OF_DATE.
  void SkipPresent(VkQueue queue, const VkPresentInfoKHR& presentInfo);
  // Maps present entries to remapped copies. false if a tracked swapchain image was not acquired;
  // asserts if another tracked swapchain of the present has an acquired image.
  bool CollectPresentCopies(const VkPresentInfoKHR& presentInfo,
                            std::vector<uint32_t>& realIndices,
                            std::vector<PresentCopy>& copies);
  // signalPresentWait: signal the destination's CopyComplete. Sets LastCopyRealIndex.
  void SubmitRemapCopy(VkQueue queue,
                       uint32_t queueFamilyIndex,
                       const PresentCopy& copy,
                       const VkPresentInfoKHR& presentInfo,
                       bool waitAppSemaphores,
                       bool signalPresentWait);
  static bool CanCopy(VkQueueFlags queueFlags);
  bool CanPresent(VkPhysicalDevice physicalDevice,
                  uint32_t queueFamilyIndex,
                  VkSurfaceKHR surface) const;
  // false if an enabled family that can present to the surface cannot copy the swapchain images
  // (or, for concurrent sharing, is not one of its queue families).
  bool PresentFamiliesCanCopy(VkDevice device,
                              VkPhysicalDevice physicalDevice,
                              const VkSwapchainCreateInfoKHR& createInfo) const;
  // false if format/usage/extent cannot be remapped (caller uses rewinds).
  bool SupportsRemapImageFormat(VkPhysicalDevice physicalDevice,
                                const VkSwapchainCreateInfoKHR& createInfo,
                                VkImageUsageFlags2KHR usage,
                                bool hasUsageFlags2) const;

  PlayerManager& m_Manager;
  std::unordered_map<VkDevice, VkPhysicalDevice> m_DeviceToPhysicalDevice;
  std::unordered_map<VkDevice, VkQueue> m_DeviceToQueue; // first queue (acquire-fail sync)
  std::unordered_map<VkDevice, std::vector<VkQueueFlags>> m_DeviceToQueueFamilyFlags;
  // From VkDeviceCreateInfo (after portability) and tracked queues.
  std::unordered_map<VkDevice, std::unordered_set<uint32_t>> m_DeviceToEnabledFamilies;
  struct QueueInfo {
    VkDevice Device = VK_NULL_HANDLE;
    uint32_t FamilyIndex = 0;
  };
  std::unordered_map<VkQueue, QueueInfo> m_Queues;
  std::unordered_map<VkSwapchainKHR, SwapchainState> m_Swapchains;
};

} // namespace vulkan
} // namespace gits
