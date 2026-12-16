// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "remapSwapchainImagesService.h"
#include "playerManager.h"
#include "handleMapService.h"
#include "configurator.h"
#include "log.h"
#include "vulkanHelpers.h"

#include <algorithm>

namespace gits {
namespace vulkan {

namespace {

constexpr uint64_t ACQUIRE_TIMEOUT_NS = 5000000000ULL;
constexpr uint32_t ACQUIRE_MAX_ATTEMPTS = 3; // then fail and signal sync objects

bool IsAcquireSuccess(VkResult result) {
  return result == VK_SUCCESS || result == VK_SUBOPTIMAL_KHR;
}

// Retry TIMEOUT/NOT_READY until the stream gets an image or attempts are exhausted.
template <typename AcquireFunction>
VkResult AcquireRealImage(AcquireFunction acquire) {
  VkResult result = acquire(ACQUIRE_TIMEOUT_NS);
  uint32_t attempts = 1;
  while ((result == VK_TIMEOUT || result == VK_NOT_READY) && attempts < ACQUIRE_MAX_ATTEMPTS) {
    LOG_WARNING << "RemapSwapchainImagesService: no swapchain image available after "
                << ACQUIRE_TIMEOUT_NS / 1000000000ULL << " s (attempt " << attempts << "/"
                << ACQUIRE_MAX_ATTEMPTS << "), retrying.";
    result = acquire(ACQUIRE_TIMEOUT_NS);
    ++attempts;
  }
  if (result == VK_TIMEOUT || result == VK_NOT_READY) {
    LOG_ERROR << "RemapSwapchainImagesService: giving up after " << attempts
              << " acquire attempts (" << (attempts * ACQUIRE_TIMEOUT_NS / 1000000000ULL)
              << " s); the stream may present without a remapped image.";
  }
  return result;
}

uint32_t FindMemoryType(const VkPhysicalDeviceMemoryProperties& properties,
                        uint32_t memoryTypeBits,
                        VkMemoryPropertyFlags requiredFlags) {
  for (uint32_t i = 0; i < properties.memoryTypeCount; ++i) {
    if ((memoryTypeBits & (1u << i)) &&
        (properties.memoryTypes[i].propertyFlags & requiredFlags) == requiredFlags) {
      return i;
    }
  }
  return UINT32_MAX;
}

} // namespace

RemapSwapchainImagesService::RemapSwapchainImagesService(PlayerManager& manager)
    : m_Manager(manager) {}

bool RemapSwapchainImagesService::IsEnabled() {
  return Configurator::Get().vulkan.player.remapSwapchainImages &&
         !Configurator::Get().common.player.renderOffscreen;
}

bool RemapSwapchainImagesService::CanCopy(VkQueueFlags queueFlags) {
  return (queueFlags & (VK_QUEUE_GRAPHICS_BIT | VK_QUEUE_COMPUTE_BIT | VK_QUEUE_TRANSFER_BIT)) != 0;
}

bool RemapSwapchainImagesService::CanPresent(VkPhysicalDevice physicalDevice,
                                             uint32_t queueFamilyIndex,
                                             VkSurfaceKHR surface) const {
  VkBool32 supported = VK_FALSE;
  const VkResult result = m_Manager.GetInstanceDispatchTable(physicalDevice)
                              .vkGetPhysicalDeviceSurfaceSupportKHR(
                                  physicalDevice, queueFamilyIndex, surface, &supported);
  return result == VK_SUCCESS && supported == VK_TRUE;
}

void RemapSwapchainImagesService::TrackDevice(VkDevice device,
                                              VkPhysicalDevice physicalDevice,
                                              const VkDeviceCreateInfo& createInfo) {
  m_DeviceToPhysicalDevice[device] = physicalDevice;
  auto& enabledFamilies = m_DeviceToEnabledFamilies[device];
  enabledFamilies.clear();
  for (uint32_t i = 0;
       createInfo.pQueueCreateInfos != nullptr && i < createInfo.queueCreateInfoCount; ++i) {
    enabledFamilies.insert(createInfo.pQueueCreateInfos[i].queueFamilyIndex);
  }
  auto& idt = m_Manager.GetInstanceDispatchTable(physicalDevice);
  uint32_t familyCount = 0;
  idt.vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &familyCount, nullptr);
  std::vector<VkQueueFamilyProperties> families(familyCount);
  idt.vkGetPhysicalDeviceQueueFamilyProperties(physicalDevice, &familyCount, families.data());
  auto& flags = m_DeviceToQueueFamilyFlags[device];
  flags.resize(familyCount);
  for (uint32_t i = 0; i < familyCount; ++i) {
    flags[i] = families[i].queueFlags;
  }
}

void RemapSwapchainImagesService::UntrackDevice(VkDevice device) {
  for (auto it = m_Swapchains.begin(); it != m_Swapchains.end();) {
    if (it->second.Device == device) {
      DestroySwapchainState(it->second);
      it = m_Swapchains.erase(it);
    } else {
      ++it;
    }
  }
  m_DeviceToPhysicalDevice.erase(device);
  m_DeviceToQueue.erase(device);
  m_DeviceToQueueFamilyFlags.erase(device);
  m_DeviceToEnabledFamilies.erase(device);
  std::erase_if(m_Queues, [device](const auto& entry) { return entry.second.Device == device; });
}

void RemapSwapchainImagesService::TrackQueue(VkDevice device,
                                             VkQueue queue,
                                             uint32_t queueFamilyIndex) {
  m_DeviceToQueue.emplace(device, queue);
  m_Queues[queue] = {device, queueFamilyIndex};
  m_DeviceToEnabledFamilies[device].insert(queueFamilyIndex);
}

bool RemapSwapchainImagesService::IsTracked(VkSwapchainKHR swapchain) const {
  return m_Swapchains.count(swapchain) != 0;
}

bool RemapSwapchainImagesService::SupportsRemapImageFormat(
    VkPhysicalDevice physicalDevice,
    const VkSwapchainCreateInfoKHR& createInfo,
    VkImageUsageFlags2KHR usage,
    bool hasUsageFlags2) const {
  VkImageCreateFlags flags = 0;
  if (createInfo.flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) {
    flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
  }

  const auto* formatList = static_cast<const VkImageFormatListCreateInfo*>(
      getPNextStructure(createInfo.pNext, VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO));
  const bool hasFormatList = formatList != nullptr && formatList->viewFormatCount > 0 &&
                             formatList->pViewFormats != nullptr;

  auto& idt = m_Manager.GetInstanceDispatchTable(physicalDevice);
  PFN_vkGetPhysicalDeviceImageFormatProperties2 getProps2 =
      idt.vkGetPhysicalDeviceImageFormatProperties2 != nullptr
          ? idt.vkGetPhysicalDeviceImageFormatProperties2
          : idt.vkGetPhysicalDeviceImageFormatProperties2KHR;

  const bool useProps2 = hasUsageFlags2 || hasFormatList;
  // UsageFlags2 and format-list probes need ImageFormatProperties2.
  if (useProps2 && getProps2 == nullptr) {
    return false;
  }

  VkImageFormatProperties properties{};
  VkResult result = VK_ERROR_FORMAT_NOT_SUPPORTED;
  if (useProps2) {
    VkImageFormatListCreateInfo localFormatList{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
    if (hasFormatList) {
      localFormatList.viewFormatCount = formatList->viewFormatCount;
      localFormatList.pViewFormats = formatList->pViewFormats;
    }
    VkImageUsageFlags2CreateInfoKHR usage2{VK_STRUCTURE_TYPE_IMAGE_USAGE_FLAGS_2_CREATE_INFO_KHR};
    usage2.usage = usage;
    VkPhysicalDeviceImageFormatInfo2 formatInfo{
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_IMAGE_FORMAT_INFO_2};
    if (hasUsageFlags2) {
      usage2.pNext = hasFormatList ? &localFormatList : nullptr;
      formatInfo.pNext = &usage2;
    } else {
      formatInfo.pNext = hasFormatList ? &localFormatList : nullptr;
    }
    formatInfo.format = createInfo.imageFormat;
    formatInfo.type = VK_IMAGE_TYPE_2D;
    formatInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    formatInfo.usage = static_cast<VkImageUsageFlags>(usage);
    formatInfo.flags = flags;
    VkImageFormatProperties2 properties2{VK_STRUCTURE_TYPE_IMAGE_FORMAT_PROPERTIES_2};
    result = getProps2(physicalDevice, &formatInfo, &properties2);
    properties = properties2.imageFormatProperties;
  } else {
    result = idt.vkGetPhysicalDeviceImageFormatProperties(
        physicalDevice, createInfo.imageFormat, VK_IMAGE_TYPE_2D, VK_IMAGE_TILING_OPTIMAL,
        static_cast<VkImageUsageFlags>(usage), flags, &properties);
  }
  return result == VK_SUCCESS && properties.maxExtent.width >= createInfo.imageExtent.width &&
         properties.maxExtent.height >= createInfo.imageExtent.height &&
         properties.maxArrayLayers >= createInfo.imageArrayLayers;
}

bool RemapSwapchainImagesService::PresentFamiliesCanCopy(
    VkDevice device,
    VkPhysicalDevice physicalDevice,
    const VkSwapchainCreateInfoKHR& createInfo) const {
  auto enabledIt = m_DeviceToEnabledFamilies.find(device);
  auto flagsIt = m_DeviceToQueueFamilyFlags.find(device);
  if (enabledIt == m_DeviceToEnabledFamilies.end() || flagsIt == m_DeviceToQueueFamilyFlags.end()) {
    return false;
  }
  const bool concurrent = createInfo.imageSharingMode == VK_SHARING_MODE_CONCURRENT;
  const uint32_t* sharedFamilies = createInfo.pQueueFamilyIndices;
  const uint32_t* sharedFamiliesEnd =
      sharedFamilies != nullptr ? sharedFamilies + createInfo.queueFamilyIndexCount : nullptr;
  for (uint32_t family : enabledIt->second) {
    if (family >= flagsIt->second.size() ||
        !CanPresent(physicalDevice, family, createInfo.surface)) {
      continue;
    }
    if (!CanCopy(flagsIt->second[family]) ||
        (concurrent && std::find(sharedFamilies, sharedFamiliesEnd, family) == sharedFamiliesEnd)) {
      return false;
    }
  }
  return true;
}

bool RemapSwapchainImagesService::PrepareSwapchainCreation(VkDevice device,
                                                           VkSwapchainCreateInfoKHR& createInfo,
                                                           VkImageUsageFlags2KHR& recordedUsage) {
  if (createInfo.presentMode == VK_PRESENT_MODE_SHARED_DEMAND_REFRESH_KHR ||
      createInfo.presentMode == VK_PRESENT_MODE_SHARED_CONTINUOUS_REFRESH_KHR ||
      (createInfo.flags & VK_SWAPCHAIN_CREATE_PROTECTED_BIT_KHR)) {
    LOG_WARNING << "RemapSwapchainImagesService: swapchain image remap does not support shared "
                   "presentable or protected swapchain images; the swapchain uses swapchain "
                   "rewinds.";
    return false;
  }

  auto physicalDeviceIt = m_DeviceToPhysicalDevice.find(device);
  if (physicalDeviceIt == m_DeviceToPhysicalDevice.end()) {
    LOG_ERROR << "RemapSwapchainImagesService: unknown device of the swapchain; the swapchain uses "
                 "swapchain rewinds.";
    return false;
  }
  VkPhysicalDevice physicalDevice = physicalDeviceIt->second;

  if (!PresentFamiliesCanCopy(device, physicalDevice, createInfo)) {
    LOG_WARNING << "RemapSwapchainImagesService: a queue family that can present to the surface "
                   "cannot copy the swapchain images, and swapchain image remap copies on the "
                   "present queue; the swapchain uses swapchain rewinds.";
    return false;
  }

  const auto* usage2Info = static_cast<const VkImageUsageFlags2CreateInfoKHR*>(
      getPNextStructure(createInfo.pNext, VK_STRUCTURE_TYPE_IMAGE_USAGE_FLAGS_2_CREATE_INFO_KHR));
  const bool hasUsageFlags2 = usage2Info != nullptr;
  recordedUsage = hasUsageFlags2 ? usage2Info->usage : createInfo.imageUsage;

  VkSurfaceCapabilitiesKHR capabilities{};
  const VkResult result = m_Manager.GetInstanceDispatchTable(physicalDevice)
                              .vkGetPhysicalDeviceSurfaceCapabilitiesKHR(
                                  physicalDevice, createInfo.surface, &capabilities);
  if (result != VK_SUCCESS ||
      !(capabilities.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT)) {
    LOG_WARNING << "RemapSwapchainImagesService: the surface does not support "
                   "VK_IMAGE_USAGE_TRANSFER_DST_BIT (surface capabilities query returned "
                << result << "); the swapchain uses swapchain rewinds.";
    return false;
  }

  // Probe first so unsupported formats rewind instead of asserting later.
  const VkImageUsageFlags2KHR virtualUsage = recordedUsage | VK_IMAGE_USAGE_2_TRANSFER_SRC_BIT_KHR;
  if (!SupportsRemapImageFormat(physicalDevice, createInfo, virtualUsage, hasUsageFlags2)) {
    LOG_WARNING << "RemapSwapchainImagesService: player-owned swapchain images with "
                   "TRANSFER_SRC are not supported for format "
                << createInfo.imageFormat << " / usage " << virtualUsage
                << "; the swapchain uses swapchain rewinds.";
    return false;
  }
  const VkImageUsageFlags2KHR realUsage = recordedUsage | VK_IMAGE_USAGE_2_TRANSFER_DST_BIT_KHR;
  if (!SupportsRemapImageFormat(physicalDevice, createInfo, realUsage, hasUsageFlags2)) {
    LOG_WARNING << "RemapSwapchainImagesService: TRANSFER_DST is not supported for format "
                << createInfo.imageFormat << " / usage " << realUsage
                << "; the swapchain uses swapchain rewinds.";
    return false;
  }

  createInfo.imageUsage |= VK_IMAGE_USAGE_TRANSFER_DST_BIT;
  if (auto* usage2 = const_cast<VkImageUsageFlags2CreateInfoKHR*>(usage2Info)) {
    usage2->usage |= VK_IMAGE_USAGE_2_TRANSFER_DST_BIT_KHR;
  }
  return true;
}

void RemapSwapchainImagesService::OnSwapchainCreated(VkDevice device,
                                                     VkSwapchainKHR swapchain,
                                                     const VkSwapchainCreateInfoKHR& createInfo,
                                                     VkImageUsageFlags2KHR recordedUsage) {
  if (IsTracked(swapchain)) {
    LOG_WARNING << "RemapSwapchainImagesService: swapchain " << swapchain
                << " was created again without vkDestroySwapchainKHR; releasing its previous "
                   "remap state.";
    OnSwapchainDestroyed(swapchain);
  }

  SwapchainState& state = m_Swapchains[swapchain];
  state.Device = device;
  state.Handle = swapchain;
  state.CreateInfo = createInfo;
  state.CreateInfo.pNext = nullptr;
  state.CreateInfo.oldSwapchain = VK_NULL_HANDLE;
  state.CreateInfo.pQueueFamilyIndices = nullptr;
  state.RecordedUsage = recordedUsage;
  state.HasUsageFlags2 =
      getPNextStructure(createInfo.pNext, VK_STRUCTURE_TYPE_IMAGE_USAGE_FLAGS_2_CREATE_INFO_KHR) !=
      nullptr;
  if (createInfo.imageSharingMode == VK_SHARING_MODE_CONCURRENT &&
      createInfo.pQueueFamilyIndices != nullptr) {
    state.QueueFamilyIndices.assign(createInfo.pQueueFamilyIndices,
                                    createInfo.pQueueFamilyIndices +
                                        createInfo.queueFamilyIndexCount);
  }
  if (createInfo.flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) {
    const auto* formatList = static_cast<const VkImageFormatListCreateInfo*>(
        getPNextStructure(createInfo.pNext, VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO));
    if (formatList != nullptr && formatList->pViewFormats != nullptr) {
      state.ViewFormats.assign(formatList->pViewFormats,
                               formatList->pViewFormats + formatList->viewFormatCount);
    }
  }

  auto& dt = m_Manager.GetDeviceDispatchTable(device);
  uint32_t realCount = 0;
  VkResult result = dt.vkGetSwapchainImagesKHR(device, swapchain, &realCount, nullptr);
  GITS_ASSERT(result == VK_SUCCESS && realCount > 0,
              "RemapSwapchainImagesService: vkGetSwapchainImagesKHR failed.");
  std::vector<VkImage> realImages(realCount);
  result = dt.vkGetSwapchainImagesKHR(device, swapchain, &realCount, realImages.data());
  GITS_ASSERT(result == VK_SUCCESS, "RemapSwapchainImagesService: vkGetSwapchainImagesKHR failed.");

  VkFenceCreateInfo fenceInfo{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
  fenceInfo.flags = VK_FENCE_CREATE_SIGNALED_BIT;
  VkSemaphoreCreateInfo semaphoreInfo{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
  state.RealImages.resize(realCount);
  for (uint32_t i = 0; i < realCount; ++i) {
    state.RealImages[i].Image = realImages[i];
    result = dt.vkCreateFence(device, &fenceInfo, nullptr, &state.RealImages[i].CopyDone);
    GITS_ASSERT(result == VK_SUCCESS, "RemapSwapchainImagesService: vkCreateFence failed.");
    result =
        dt.vkCreateSemaphore(device, &semaphoreInfo, nullptr, &state.RealImages[i].CopyComplete);
    GITS_ASSERT(result == VK_SUCCESS, "RemapSwapchainImagesService: vkCreateSemaphore failed.");
  }
  const VkPhysicalDevice physicalDevice = m_DeviceToPhysicalDevice.at(device);
  VkSurfaceCapabilitiesKHR capabilities{};
  if (m_Manager.GetInstanceDispatchTable(physicalDevice)
              .vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physicalDevice, createInfo.surface,
                                                         &capabilities) == VK_SUCCESS &&
      capabilities.minImageCount <= realCount) {
    state.MaxAcquiredImages = realCount - capabilities.minImageCount + 1;
  }
  CreateCopyCommandResources(state);

  LOG_INFO << "RemapSwapchainImagesService: remapping the images of swapchain " << swapchain << " ("
           << realCount << " real images, " << createInfo.imageExtent.width << "x"
           << createInfo.imageExtent.height << ", format " << createInfo.imageFormat << ").";
}

void RemapSwapchainImagesService::CreateCopyCommandResources(SwapchainState& state) {
  auto flagsIt = m_DeviceToQueueFamilyFlags.find(state.Device);
  GITS_ASSERT(flagsIt != m_DeviceToQueueFamilyFlags.end(),
              "RemapSwapchainImagesService: missing queue family flags for the device.");
  auto enabledIt = m_DeviceToEnabledFamilies.find(state.Device);
  GITS_ASSERT(enabledIt != m_DeviceToEnabledFamilies.end(),
              "RemapSwapchainImagesService: missing enabled queue families for the device.");

  auto& dt = m_Manager.GetDeviceDispatchTable(state.Device);
  const VkPhysicalDevice physicalDevice = m_DeviceToPhysicalDevice.at(state.Device);
  const uint32_t realCount = static_cast<uint32_t>(state.RealImages.size());
  const uint32_t familyCount = static_cast<uint32_t>(flagsIt->second.size());

  // Pools need an enabled family; their queues may be retrieved after the swapchain is created.
  for (uint32_t family : enabledIt->second) {
    if (family >= familyCount || !CanCopy(flagsIt->second[family]) ||
        !CanPresent(physicalDevice, family, state.CreateInfo.surface)) {
      continue;
    }

    CopyCmdData copyCmd{};
    VkCommandPoolCreateInfo poolInfo{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    poolInfo.flags =
        VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    poolInfo.queueFamilyIndex = family;
    VkResult result =
        dt.vkCreateCommandPool(state.Device, &poolInfo, nullptr, &copyCmd.CommandPool);
    GITS_ASSERT(result == VK_SUCCESS, "RemapSwapchainImagesService: vkCreateCommandPool failed.");

    copyCmd.CommandBuffers.resize(realCount);
    VkCommandBufferAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    allocateInfo.commandPool = copyCmd.CommandPool;
    allocateInfo.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    allocateInfo.commandBufferCount = realCount;
    result =
        dt.vkAllocateCommandBuffers(state.Device, &allocateInfo, copyCmd.CommandBuffers.data());
    GITS_ASSERT(result == VK_SUCCESS,
                "RemapSwapchainImagesService: vkAllocateCommandBuffers failed.");
    state.CopyCmdDataByFamily.emplace(family, std::move(copyCmd));
  }
}

void RemapSwapchainImagesService::OnSwapchainDestroyed(VkSwapchainKHR swapchain) {
  auto it = m_Swapchains.find(swapchain);
  if (it == m_Swapchains.end()) {
    return;
  }
  DestroySwapchainState(it->second);
  m_Swapchains.erase(it);
}

void RemapSwapchainImagesService::DestroySwapchainState(SwapchainState& state) {
  auto& dt = m_Manager.GetDeviceDispatchTable(state.Device);
  for (auto& realImage : state.RealImages) {
    dt.vkWaitForFences(state.Device, 1, &realImage.CopyDone, VK_TRUE, UINT64_MAX);
  }
  // CopyDone covers the copy, not the present that waits on CopyComplete.
  if (state.LastPresentQueue != VK_NULL_HANDLE) {
    dt.vkQueueWaitIdle(state.LastPresentQueue);
  }
  for (auto& realImage : state.RealImages) {
    dt.vkDestroyFence(state.Device, realImage.CopyDone, nullptr);
    dt.vkDestroySemaphore(state.Device, realImage.CopyComplete, nullptr);
  }
  for (auto& [queueFamilyIndex, copyCmd] : state.CopyCmdDataByFamily) {
    (void)queueFamilyIndex;
    dt.vkDestroyCommandPool(state.Device, copyCmd.CommandPool, nullptr);
  }
  for (auto& virtualImage : state.VirtualImages) {
    dt.vkDestroyImage(state.Device, virtualImage.Image, nullptr);
    dt.vkFreeMemory(state.Device, virtualImage.Memory, nullptr);
  }
  state = SwapchainState{};
}

void RemapSwapchainImagesService::CreateVirtualImages(SwapchainState& state, uint32_t imageCount) {
  if (state.VirtualImages.size() >= imageCount) {
    return;
  }
  auto physicalDeviceIt = m_DeviceToPhysicalDevice.find(state.Device);
  GITS_ASSERT(physicalDeviceIt != m_DeviceToPhysicalDevice.end(),
              "RemapSwapchainImagesService: unknown device of the swapchain.");
  VkPhysicalDevice physicalDevice = physicalDeviceIt->second;
  VkPhysicalDeviceMemoryProperties memoryProperties{};
  m_Manager.GetInstanceDispatchTable(physicalDevice)
      .vkGetPhysicalDeviceMemoryProperties(physicalDevice, &memoryProperties);
  auto& dt = m_Manager.GetDeviceDispatchTable(state.Device);
  const VkSwapchainCreateInfoKHR& ci = state.CreateInfo;

  VkImageFormatListCreateInfo formatList{VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO};
  formatList.viewFormatCount = static_cast<uint32_t>(state.ViewFormats.size());
  formatList.pViewFormats = state.ViewFormats.data();
  const VkImageUsageFlags2KHR virtualUsage =
      state.RecordedUsage | VK_IMAGE_USAGE_2_TRANSFER_SRC_BIT_KHR;
  VkImageUsageFlags2CreateInfoKHR usage2{VK_STRUCTURE_TYPE_IMAGE_USAGE_FLAGS_2_CREATE_INFO_KHR};
  usage2.usage = virtualUsage;
  VkImageCreateInfo imageInfo{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
  if (state.HasUsageFlags2) {
    usage2.pNext = state.ViewFormats.empty() ? nullptr : &formatList;
    imageInfo.pNext = &usage2;
  } else {
    imageInfo.pNext = state.ViewFormats.empty() ? nullptr : &formatList;
  }
  if (ci.flags & VK_SWAPCHAIN_CREATE_MUTABLE_FORMAT_BIT_KHR) {
    imageInfo.flags |= VK_IMAGE_CREATE_MUTABLE_FORMAT_BIT | VK_IMAGE_CREATE_EXTENDED_USAGE_BIT;
  }
  imageInfo.imageType = VK_IMAGE_TYPE_2D;
  imageInfo.format = ci.imageFormat;
  imageInfo.extent = {ci.imageExtent.width, ci.imageExtent.height, 1};
  imageInfo.mipLevels = 1;
  imageInfo.arrayLayers = ci.imageArrayLayers;
  imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
  imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
  imageInfo.usage = static_cast<VkImageUsageFlags>(virtualUsage); // unused when UsageFlags2 is set
  imageInfo.sharingMode = ci.imageSharingMode;
  imageInfo.queueFamilyIndexCount = static_cast<uint32_t>(state.QueueFamilyIndices.size());
  imageInfo.pQueueFamilyIndices = state.QueueFamilyIndices.data();
  imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

  const size_t firstNew = state.VirtualImages.size();
  state.VirtualImages.resize(imageCount);
  for (size_t i = firstNew; i < imageCount; ++i) {
    VirtualImage& virtualImage = state.VirtualImages[i];
    VkResult result = dt.vkCreateImage(state.Device, &imageInfo, nullptr, &virtualImage.Image);
    GITS_ASSERT(result == VK_SUCCESS, "RemapSwapchainImagesService: vkCreateImage failed.");

    VkMemoryRequirements requirements{};
    dt.vkGetImageMemoryRequirements(state.Device, virtualImage.Image, &requirements);
    VkMemoryAllocateInfo allocateInfo{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocateInfo.allocationSize = requirements.size;
    allocateInfo.memoryTypeIndex = FindMemoryType(memoryProperties, requirements.memoryTypeBits,
                                                  VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (allocateInfo.memoryTypeIndex == UINT32_MAX) {
      allocateInfo.memoryTypeIndex =
          FindMemoryType(memoryProperties, requirements.memoryTypeBits, 0);
    }
    GITS_ASSERT(allocateInfo.memoryTypeIndex != UINT32_MAX,
                "RemapSwapchainImagesService: no memory type for a player-owned swapchain image.");
    result = dt.vkAllocateMemory(state.Device, &allocateInfo, nullptr, &virtualImage.Memory);
    GITS_ASSERT(result == VK_SUCCESS,
                "RemapSwapchainImagesService: vkAllocateMemory failed for a player-owned swapchain "
                "image; the system lacks the memory to replay with swapchain image remap.");
    result = dt.vkBindImageMemory(state.Device, virtualImage.Image, virtualImage.Memory, 0);
    GITS_ASSERT(result == VK_SUCCESS, "RemapSwapchainImagesService: vkBindImageMemory failed.");
  }
}

void RemapSwapchainImagesService::GetSwapchainImages(vkGetSwapchainImagesKHRCommand& command) {
  command.m_Skip = true;
  if (command.m_pSwapchainImages.Value == nullptr || command.m_pSwapchainImages.Size == 0) {
    return;
  }
  SwapchainState& state = m_Swapchains.at(command.m_swapchain.Value);
  const uint32_t count = command.m_pSwapchainImages.Size;
  CreateVirtualImages(state, count);
  for (uint32_t i = 0; i < count; ++i) {
    command.m_pSwapchainImages.Value[i] = state.VirtualImages[i].Image;
    if (i < command.m_pSwapchainImages.Keys.size()) {
      HandleMapService::Get().SetHandle(command.m_pSwapchainImages.Keys[i],
                                        reinterpret_cast<uint64_t>(state.VirtualImages[i].Image));
    }
  }
}

void RemapSwapchainImagesService::AcquireNextImage(vkAcquireNextImageKHRCommand& command) {
  command.m_Skip = true;
  if (!IsAcquireSuccess(command.m_Return.Value)) {
    return; // capture already failed
  }
  VkDevice device = command.m_device.Value;
  VkSwapchainKHR swapchain = command.m_swapchain.Value;
  AssertCanAcquire(swapchain);
  auto& dt = m_Manager.GetDeviceDispatchTable(device);
  uint32_t realIndex = UINT32_MAX;
  command.m_Return.Value = AcquireRealImage([&](uint64_t timeout) {
    return dt.vkAcquireNextImageKHR(device, swapchain, timeout, command.m_semaphore.Value,
                                    command.m_fence.Value, &realIndex);
  });
  if (!IsAcquireSuccess(command.m_Return.Value)) {
    SignalAcquireSync(device, command.m_semaphore.Value, command.m_fence.Value);
  }
  FinishAcquire(swapchain, *command.m_pImageIndex.Value, command.m_Return.Value, realIndex);
}

void RemapSwapchainImagesService::AcquireNextImage2(vkAcquireNextImage2KHRCommand& command) {
  command.m_Skip = true;
  if (!IsAcquireSuccess(command.m_Return.Value)) {
    return;
  }
  VkDevice device = command.m_device.Value;
  VkAcquireNextImageInfoKHR acquireInfo = *command.m_pAcquireInfo.Value;
  AssertCanAcquire(acquireInfo.swapchain);
  auto& dt = m_Manager.GetDeviceDispatchTable(device);
  uint32_t realIndex = UINT32_MAX;
  command.m_Return.Value = AcquireRealImage([&](uint64_t timeout) {
    acquireInfo.timeout = timeout;
    return dt.vkAcquireNextImage2KHR(device, &acquireInfo, &realIndex);
  });
  if (!IsAcquireSuccess(command.m_Return.Value)) {
    SignalAcquireSync(device, acquireInfo.semaphore, acquireInfo.fence);
  }
  FinishAcquire(acquireInfo.swapchain, *command.m_pImageIndex.Value, command.m_Return.Value,
                realIndex);
}

void RemapSwapchainImagesService::AssertCanAcquire(VkSwapchainKHR swapchain) const {
  const SwapchainState& state = m_Swapchains.at(swapchain);
  const auto acquired = static_cast<uint32_t>(std::count_if(
      state.VirtualImages.begin(), state.VirtualImages.end(),
      [](const VirtualImage& image) { return image.AcquiredRealIndex != UINT32_MAX; }));
  if (acquired < state.MaxAcquiredImages) {
    return;
  }
  LOG_ERROR << "RemapSwapchainImagesService: the stream holds " << acquired
            << " acquired images of swapchain " << swapchain << ", but the driver allows "
            << state.MaxAcquiredImages << " (" << state.RealImages.size()
            << " real images); the acquire cannot complete.";
  GITS_ASSERT(false,
              "RemapSwapchainImagesService: the driver provides too few swapchain images for the "
              "stream; replay it on a system whose driver provides more swapchain images.");
}

void RemapSwapchainImagesService::FinishAcquire(VkSwapchainKHR swapchain,
                                                uint32_t recordedIndex,
                                                VkResult result,
                                                uint32_t realIndex) {
  if (!IsAcquireSuccess(result)) {
    LOG_ERROR << "RemapSwapchainImagesService: acquiring an image of swapchain " << swapchain
              << " returned " << result << " where the stream acquired image " << recordedIndex
              << ".";
    return;
  }
  SwapchainState& state = m_Swapchains.at(swapchain);
  CreateVirtualImages(state, recordedIndex + 1);
  VirtualImage& virtualImage = state.VirtualImages[recordedIndex];
  if (virtualImage.AcquiredRealIndex != UINT32_MAX) {
    LOG_WARNING << "RemapSwapchainImagesService: image " << recordedIndex << " of swapchain "
                << swapchain << " acquired again before it was presented.";
  }
  if (virtualImage.LastCopyRealIndex != UINT32_MAX) {
    GITS_ASSERT(virtualImage.LastCopyRealIndex < state.RealImages.size(),
                "RemapSwapchainImagesService: LastCopyRealIndex out of range.");
    auto& dt = m_Manager.GetDeviceDispatchTable(state.Device);
    dt.vkWaitForFences(state.Device, 1, &state.RealImages[virtualImage.LastCopyRealIndex].CopyDone,
                       VK_TRUE, UINT64_MAX);
  }
  virtualImage.AcquiredRealIndex = realIndex;
  LOG_TRACE << "RemapSwapchainImagesService: image " << recordedIndex << " of swapchain "
            << swapchain << " is real image " << realIndex << ".";
}

void RemapSwapchainImagesService::SignalAcquireSync(VkDevice device,
                                                    VkSemaphore semaphore,
                                                    VkFence fence) {
  if (semaphore == VK_NULL_HANDLE && fence == VK_NULL_HANDLE) {
    return;
  }
  auto queueIt = m_DeviceToQueue.find(device);
  if (queueIt == m_DeviceToQueue.end()) {
    LOG_ERROR << "RemapSwapchainImagesService: no queue tracked for the device; cannot signal the "
                 "failed acquire's semaphore/fence and later stream waits may hang.";
    return;
  }
  VkQueue queue = queueIt->second;
  VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submitInfo.signalSemaphoreCount = (semaphore != VK_NULL_HANDLE) ? 1u : 0u;
  submitInfo.pSignalSemaphores = (semaphore != VK_NULL_HANDLE) ? &semaphore : nullptr;
  const VkResult result =
      m_Manager.GetDeviceDispatchTable(device).vkQueueSubmit(queue, 1, &submitInfo, fence);
  if (result == VK_SUCCESS) {
    m_Manager.GetFencePendingSignalService().MarkPending(fence);
  } else {
    LOG_ERROR << "RemapSwapchainImagesService: signaling the failed acquire's semaphore/fence "
                 "returned "
              << result << ".";
  }
}

RemapSwapchainImagesService::VirtualImage* RemapSwapchainImagesService::FindAcquiredImage(
    SwapchainState& state, uint32_t recordedIndex) {
  if (recordedIndex >= state.VirtualImages.size() ||
      state.VirtualImages[recordedIndex].AcquiredRealIndex == UINT32_MAX) {
    return nullptr;
  }
  return &state.VirtualImages[recordedIndex];
}

VkCommandBuffer RemapSwapchainImagesService::GetCommandBuffer(SwapchainState& state,
                                                              uint32_t realIndex,
                                                              uint32_t queueFamilyIndex) const {
  auto familyIt = state.CopyCmdDataByFamily.find(queueFamilyIndex);
  GITS_ASSERT(familyIt != state.CopyCmdDataByFamily.end(),
              "RemapSwapchainImagesService: the present queue family cannot copy the swapchain "
              "images; disable RemapSwapchainImages to use swapchain rewinds.");
  GITS_ASSERT(
      realIndex < familyIt->second.CommandBuffers.size(),
      "RemapSwapchainImagesService: real image index out of range for copy command buffer.");
  return familyIt->second.CommandBuffers[realIndex];
}

void RemapSwapchainImagesService::RecordCopy(SwapchainState& state,
                                             VkCommandBuffer commandBuffer,
                                             VirtualImage& source,
                                             VkImage realImage) {
  auto& dt = m_Manager.GetDeviceDispatchTable(state.Device);
  const VkImageSubresourceRange range{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0,
                                      state.CreateInfo.imageArrayLayers};

  VkImageMemoryBarrier barriers[2]{};
  for (auto& barrier : barriers) {
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.subresourceRange = range;
  }
  barriers[0].image = source.Image;
  barriers[0].srcAccessMask = VK_ACCESS_MEMORY_WRITE_BIT;
  barriers[0].dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  barriers[0].oldLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  barriers[0].newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barriers[1].image = realImage;
  barriers[1].srcAccessMask = 0;
  barriers[1].dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barriers[1].oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
  barriers[1].newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  dt.vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 2, barriers);

  VkImageCopy region{};
  region.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, state.CreateInfo.imageArrayLayers};
  region.dstSubresource = region.srcSubresource;
  region.extent = {state.CreateInfo.imageExtent.width, state.CreateInfo.imageExtent.height, 1};
  dt.vkCmdCopyImage(commandBuffer, source.Image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, realImage,
                    VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &region);

  barriers[0].srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
  barriers[0].dstAccessMask = 0;
  barriers[0].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
  barriers[0].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  barriers[1].srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
  barriers[1].dstAccessMask = 0;
  barriers[1].oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
  barriers[1].newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
  dt.vkCmdPipelineBarrier(commandBuffer, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 2,
                          barriers);
}

void RemapSwapchainImagesService::ConsumeWaitSemaphores(VkQueue queue,
                                                        const VkPresentInfoKHR& presentInfo) {
  if (presentInfo.waitSemaphoreCount == 0 || presentInfo.pWaitSemaphores == nullptr) {
    return;
  }
  std::vector<VkPipelineStageFlags> stages(presentInfo.waitSemaphoreCount,
                                           VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
  VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  submitInfo.waitSemaphoreCount = presentInfo.waitSemaphoreCount;
  submitInfo.pWaitSemaphores = presentInfo.pWaitSemaphores;
  submitInfo.pWaitDstStageMask = stages.data();
  const VkResult result =
      m_Manager.GetDeviceDispatchTable(queue).vkQueueSubmit(queue, 1, &submitInfo, VK_NULL_HANDLE);
  if (result != VK_SUCCESS) {
    LOG_ERROR << "RemapSwapchainImagesService: consuming present wait semaphores returned "
              << result << ".";
  }
}

void RemapSwapchainImagesService::SignalPresentFences(VkQueue queue,
                                                      const VkPresentInfoKHR& presentInfo) {
  const auto* fenceInfo = static_cast<const VkSwapchainPresentFenceInfoKHR*>(
      getPNextStructure(presentInfo.pNext, VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR));
  if (fenceInfo == nullptr || fenceInfo->pFences == nullptr) {
    return;
  }
  auto& dt = m_Manager.GetDeviceDispatchTable(queue);
  for (uint32_t i = 0; i < fenceInfo->swapchainCount; ++i) {
    if (fenceInfo->pFences[i] == VK_NULL_HANDLE) {
      continue;
    }
    VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    const VkResult result = dt.vkQueueSubmit(queue, 1, &submitInfo, fenceInfo->pFences[i]);
    if (result == VK_SUCCESS) {
      m_Manager.GetFencePendingSignalService().MarkPending(fenceInfo->pFences[i]);
    } else {
      LOG_ERROR << "RemapSwapchainImagesService: signaling a present fence after skipping the "
                   "present returned "
                << result << ".";
    }
  }
}

void RemapSwapchainImagesService::SubmitRemapCopy(VkQueue queue,
                                                  uint32_t queueFamilyIndex,
                                                  const PresentCopy& copy,
                                                  const VkPresentInfoKHR& presentInfo,
                                                  bool waitAppSemaphores,
                                                  bool signalPresentWait) {
  SwapchainState& state = *copy.State;
  VirtualImage& source = *copy.Source;
  RealImage& destination = *copy.Destination;
  auto& dt = m_Manager.GetDeviceDispatchTable(queue);
  dt.vkWaitForFences(state.Device, 1, &destination.CopyDone, VK_TRUE, UINT64_MAX);
  dt.vkResetFences(state.Device, 1, &destination.CopyDone);

  VkCommandBuffer commandBuffer = GetCommandBuffer(state, copy.RealIndex, queueFamilyIndex);
  dt.vkResetCommandBuffer(commandBuffer, 0);
  VkCommandBufferBeginInfo beginInfo{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
  beginInfo.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
  dt.vkBeginCommandBuffer(commandBuffer, &beginInfo);
  RecordCopy(state, commandBuffer, source, destination.Image);
  dt.vkEndCommandBuffer(commandBuffer);

  VkSubmitInfo submitInfo{VK_STRUCTURE_TYPE_SUBMIT_INFO};
  std::vector<VkPipelineStageFlags> waitStages;
  if (waitAppSemaphores) {
    waitStages.assign(presentInfo.waitSemaphoreCount, VK_PIPELINE_STAGE_TRANSFER_BIT);
    submitInfo.waitSemaphoreCount = presentInfo.waitSemaphoreCount;
    submitInfo.pWaitSemaphores = presentInfo.pWaitSemaphores;
    submitInfo.pWaitDstStageMask = waitStages.data();
  }
  submitInfo.commandBufferCount = 1;
  submitInfo.pCommandBuffers = &commandBuffer;
  if (signalPresentWait) {
    submitInfo.signalSemaphoreCount = 1;
    submitInfo.pSignalSemaphores = &destination.CopyComplete;
  }
  const VkResult result = dt.vkQueueSubmit(queue, 1, &submitInfo, destination.CopyDone);
  GITS_ASSERT(result == VK_SUCCESS,
              "RemapSwapchainImagesService: submitting the swapchain image copy failed.");
  source.AcquiredRealIndex = UINT32_MAX;
  source.LastCopyRealIndex = copy.RealIndex;
}

void RemapSwapchainImagesService::SkipPresent(VkQueue queue, const VkPresentInfoKHR& presentInfo) {
  // Present fences let the stream recycle the waits; signal them only after consuming the waits.
  ConsumeWaitSemaphores(queue, presentInfo);
  SignalPresentFences(queue, presentInfo);
  if (presentInfo.pResults != nullptr) {
    for (uint32_t i = 0; i < presentInfo.swapchainCount; ++i) {
      presentInfo.pResults[i] = VK_ERROR_OUT_OF_DATE_KHR;
    }
  }
}

bool RemapSwapchainImagesService::CollectPresentCopies(const VkPresentInfoKHR& presentInfo,
                                                       std::vector<uint32_t>& realIndices,
                                                       std::vector<PresentCopy>& copies) {
  bool allAcquired = true;
  for (uint32_t i = 0; i < presentInfo.swapchainCount; ++i) {
    auto it = m_Swapchains.find(presentInfo.pSwapchains[i]);
    if (it == m_Swapchains.end()) {
      continue;
    }
    SwapchainState& state = it->second;
    VirtualImage* source = FindAcquiredImage(state, presentInfo.pImageIndices[i]);
    if (source == nullptr) {
      LOG_ERROR << "RemapSwapchainImagesService: image " << presentInfo.pImageIndices[i]
                << " of swapchain " << presentInfo.pSwapchains[i]
                << " is presented, but no real swapchain image was acquired for it; skipping the "
                   "present.";
      allAcquired = false;
      continue;
    }
    const uint32_t realIndex = source->AcquiredRealIndex;
    realIndices[i] = realIndex;
    copies.push_back({&state, source, &state.RealImages[realIndex], realIndex});
  }
  GITS_ASSERT(allAcquired || copies.empty(),
              "RemapSwapchainImagesService: skipping the present would leave the acquired images "
              "of its other swapchains held; disable RemapSwapchainImages to use swapchain "
              "rewinds.");
  return allAcquired;
}

bool RemapSwapchainImagesService::PreparePresent(VkQueue queue,
                                                 const VkPresentInfoKHR& presentInfo,
                                                 std::vector<uint32_t>& realIndices,
                                                 VkSemaphore& presentWaitSemaphore) {
  realIndices.assign(presentInfo.pImageIndices,
                     presentInfo.pImageIndices + presentInfo.swapchainCount);

  std::vector<PresentCopy> copies;
  if (!CollectPresentCopies(presentInfo, realIndices, copies)) {
    SkipPresent(queue, presentInfo);
    return false;
  }
  GITS_ASSERT(!copies.empty(),
              "RemapSwapchainImagesService: the present has no tracked swapchain.");

  auto queueIt = m_Queues.find(queue);
  GITS_ASSERT(queueIt != m_Queues.end(),
              "RemapSwapchainImagesService: unknown queue family of the present queue.");
  const uint32_t queueFamilyIndex = queueIt->second.FamilyIndex;

  // The first copy waits on the app semaphores; the last one signals the present wait.
  for (size_t i = 0; i < copies.size(); ++i) {
    SubmitRemapCopy(queue, queueFamilyIndex, copies[i], presentInfo, i == 0,
                    i + 1 == copies.size());
    copies[i].State->LastPresentQueue = queue;
  }
  presentWaitSemaphore = copies.back().Destination->CopyComplete;
  return true;
}

void RemapSwapchainImagesService::ReleaseImages(const VkReleaseSwapchainImagesInfoKHR& releaseInfo,
                                                std::vector<uint32_t>& realIndices) {
  realIndices.clear();
  SwapchainState& state = m_Swapchains.at(releaseInfo.swapchain);
  for (uint32_t i = 0; i < releaseInfo.imageIndexCount; ++i) {
    VirtualImage* image = FindAcquiredImage(state, releaseInfo.pImageIndices[i]);
    if (image == nullptr) {
      LOG_WARNING << "RemapSwapchainImagesService: image " << releaseInfo.pImageIndices[i]
                  << " of swapchain " << releaseInfo.swapchain
                  << " is released, but no real swapchain image was acquired for it.";
      continue;
    }
    realIndices.push_back(image->AcquiredRealIndex);
    image->AcquiredRealIndex = UINT32_MAX;
  }
}

} // namespace vulkan
} // namespace gits
