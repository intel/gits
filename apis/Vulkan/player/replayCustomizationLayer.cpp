// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "replayCustomizationLayer.h"
#include "playerManager.h"
#include "swapchainImageSyncService.h"
#include "configurator.h"
#include "externalHandleService.h"
#include "suppressNames.h"
#include "vulkanHelpers.h"
#include "log.h"

#include <algorithm>
#include <thread>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <initializer_list>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

namespace gits {
namespace vulkan {

namespace {
bool SkipTraceRays() {
  const auto& cfg = Configurator::Get().vulkan.player;
  return cfg.skipTraceRays || cfg.skipAllRayTracing;
}

bool SkipAccelerationStructureWork() {
  return Configurator::Get().vulkan.player.skipAllRayTracing;
}

bool HasDeviceExtension(const VkDeviceCreateInfo* createInfo, const char* extensionName) {
  if (!createInfo || !extensionName) {
    return false;
  }
  for (uint32_t i = 0; i < createInfo->enabledExtensionCount; ++i) {
    if (std::strcmp(createInfo->ppEnabledExtensionNames[i], extensionName) == 0) {
      return true;
    }
  }
  return false;
}

// vk.xml gives VkDeviceOrHostAddress no selector, so the coder byte-copies the union and the
// capture-process hostAddress these entry points use reaches the player verbatim. Call sites guard
// this with CALL_ONCE - see the host-address section of docs/documentation/Vulkan/Overview.md.
std::string GetSkippedHostAddressMessage(const char* commandName) {
  return std::string(commandName) +
         ": skipped. It addresses its payload through VkDeviceOrHostAddress host pointers, which "
         "are capture-process addresses the recorder never followed. Content it would have "
         "written is missing unless the stream carries it as a mapped-memory update.";
}
} // namespace

thread_local VkResult ReplayCustomizationLayer::tl_recorderReturnValue{VK_SUCCESS};
thread_local uint64_t ReplayCustomizationLayer::tl_recorderSemaphoreCounterValue{0};
thread_local VkDeviceAddress ReplayCustomizationLayer::tl_recorderDeviceAddress{0};
thread_local std::vector<const char*> ReplayCustomizationLayer::tl_instanceLayerNames;
thread_local std::vector<const char*> ReplayCustomizationLayer::tl_instanceExtensionNames;
thread_local std::vector<const char*> ReplayCustomizationLayer::tl_deviceExtensionNames;

namespace {

thread_local std::vector<VkBaseInStructure*> tl_instancepNextNodes;

void SnapshotPNextChain(const VkInstanceCreateInfo* createInfo) {
  auto& nodes = tl_instancepNextNodes;
  nodes.clear();
  auto* node =
      const_cast<VkBaseInStructure*>(reinterpret_cast<const VkBaseInStructure*>(createInfo->pNext));
  while (node) {
    nodes.push_back(node);
    node = const_cast<VkBaseInStructure*>(node->pNext);
  }
}

void RestorePNextChain(VkInstanceCreateInfo* createInfo) {
  auto& nodes = tl_instancepNextNodes;
  if (nodes.empty()) {
    createInfo->pNext = nullptr;
    return;
  }
  createInfo->pNext = nodes.front();
  for (size_t i = 1; i < nodes.size(); ++i) {
    nodes[i - 1]->pNext = nodes[i];
  }
  nodes.back()->pNext = nullptr;
  nodes.clear();
}

} // namespace

void ReplayCustomizationLayer::Post(vkCreateInstanceCommand& command) {
  if (command.m_pCreateInfo.Value) {
    RestorePNextChain(command.m_pCreateInfo.Value);
    m_Manager.GetValidationLayerService().FinishInstanceCreate(command.m_pCreateInfo.Value);
  }
  // A failed create leaves pInstance untouched, so dereferencing it would fault.
  if (command.m_Return.Value != VK_SUCCESS || !command.m_pInstance.Value) {
    return;
  }
  m_Manager.LoadInstanceFunctions(*command.m_pInstance.Value);
  m_Manager.GetValidationLayerService().TrackInstance(*command.m_pInstance.Value);
}

void ReplayCustomizationLayer::Pre(vkDestroyInstanceCommand& command) {
  m_Manager.GetValidationLayerService().UntrackInstance(command.m_instance.Value);
}

void ReplayCustomizationLayer::Post(vkCreateDeviceCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS || !command.m_pDevice.Value) {
    return;
  }
  void* dispatchKey = *reinterpret_cast<void**>(command.m_physicalDevice.Value);
  auto device = *command.m_pDevice.Value;

  m_Manager.LoadDeviceFunctions(dispatchKey, device);
  m_Manager.GetDeviceDiagnosticService().TrackDevice(
      command.m_physicalDevice.Value, *command.m_pDevice.Value, command.m_pCreateInfo.Value);

  DeviceMemoryInfo memoryInfo{};
  m_Manager.GetInstanceDispatchTable(command.m_physicalDevice.Value)
      .vkGetPhysicalDeviceMemoryProperties(command.m_physicalDevice.Value,
                                           &memoryInfo.MemoryProperties);
  if (command.m_pCreateInfo.Value) {
    memoryInfo.DeviceGroupSize = GetDeviceGroupSize(*command.m_pCreateInfo.Value);
  }
  if (HasDeviceExtension(command.m_pCreateInfo.Value, VK_EXT_DESCRIPTOR_BUFFER_EXTENSION_NAME)) {
    auto& dt = m_Manager.GetInstanceDispatchTable(command.m_physicalDevice.Value);
    auto vkGetPhysicalDeviceProperties2Unified = dt.vkGetPhysicalDeviceProperties2
                                                     ? dt.vkGetPhysicalDeviceProperties2
                                                     : dt.vkGetPhysicalDeviceProperties2KHR;
    GITS_ASSERT(vkGetPhysicalDeviceProperties2Unified,
                "VK_EXT_descriptor_buffer is enabled but physical device properties cannot be "
                "queried.");

    memoryInfo.DescriptorBufferProperties.sType =
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_BUFFER_PROPERTIES_EXT;
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                           &memoryInfo.DescriptorBufferProperties};
    vkGetPhysicalDeviceProperties2Unified(command.m_physicalDevice.Value, &properties);
    memoryInfo.DescriptorBufferEnabled = true;
  }
  if (HasDeviceExtension(command.m_pCreateInfo.Value, VK_EXT_DESCRIPTOR_HEAP_EXTENSION_NAME)) {
    auto& dt = m_Manager.GetInstanceDispatchTable(command.m_physicalDevice.Value);
    auto vkGetPhysicalDeviceProperties2Unified = dt.vkGetPhysicalDeviceProperties2
                                                     ? dt.vkGetPhysicalDeviceProperties2
                                                     : dt.vkGetPhysicalDeviceProperties2KHR;
    GITS_ASSERT(vkGetPhysicalDeviceProperties2Unified,
                "VK_EXT_descriptor_heap is enabled but physical device properties cannot be "
                "queried.");

    memoryInfo.DescriptorHeapProperties.sType =
        VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DESCRIPTOR_HEAP_PROPERTIES_EXT;
    VkPhysicalDeviceProperties2 properties{VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2,
                                           &memoryInfo.DescriptorHeapProperties};
    vkGetPhysicalDeviceProperties2Unified(command.m_physicalDevice.Value, &properties);
    memoryInfo.DescriptorHeapEnabled = true;
  }
  {
    std::lock_guard<std::mutex> lock(m_DeviceMemoryInfosMutex);
    m_DeviceMemoryInfos[device] = memoryInfo;
  }

  m_RayTracingService.OnPostCreateDevice(command);
}

void ReplayCustomizationLayer::Pre(vkDestroyDeviceCommand& command) {
  m_Manager.GetSwapchainImageSyncService().UntrackDevice(command.m_device.Value);
  m_Manager.GetDeviceDiagnosticService().UntrackDevice(command.m_device.Value);
  m_RayTracingService.OnPreDestroyDevice(command);
  std::lock_guard<std::mutex> lock(m_DeviceMemoryInfosMutex);
  m_DeviceMemoryInfos.erase(command.m_device.Value);
}

bool ReplayCustomizationLayer::GetDescriptorBufferProperties(
    VkDevice device, VkPhysicalDeviceDescriptorBufferPropertiesEXT& properties) {
  std::lock_guard<std::mutex> lock(m_DeviceMemoryInfosMutex);
  auto it = m_DeviceMemoryInfos.find(device);
  if (it == m_DeviceMemoryInfos.end() || !it->second.DescriptorBufferEnabled) {
    return false;
  }
  properties = it->second.DescriptorBufferProperties;
  return true;
}

bool ReplayCustomizationLayer::GetDescriptorHeapProperties(
    VkDevice device, VkPhysicalDeviceDescriptorHeapPropertiesEXT& properties) {
  std::lock_guard<std::mutex> lock(m_DeviceMemoryInfosMutex);
  auto it = m_DeviceMemoryInfos.find(device);
  if (it == m_DeviceMemoryInfos.end() || !it->second.DescriptorHeapEnabled) {
    return false;
  }
  properties = it->second.DescriptorHeapProperties;
  return true;
}

void ReplayCustomizationLayer::ValidateOpaqueCaptureDescriptorDataSize(uint32_t recordedSize,
                                                                       size_t replaySize,
                                                                       const char* commandName) {
  GITS_ASSERT(recordedSize == replaySize, std::string(commandName) +
                                              ": recorded opaque capture descriptor data size (" +
                                              std::to_string(recordedSize) +
                                              ") differs from the replay physical device size (" +
                                              std::to_string(replaySize) + ").");
}

void ReplayCustomizationLayer::ValidateOpaqueCaptureDataSize(size_t recordedSize,
                                                             size_t replaySize,
                                                             const char* commandName) {
  GITS_ASSERT(recordedSize == replaySize, std::string(commandName) +
                                              ": recorded opaque capture data size (" +
                                              std::to_string(recordedSize) +
                                              ") differs from the replay physical device size (" +
                                              std::to_string(replaySize) + ").");
}

void ReplayCustomizationLayer::Pre(vkCreateBufferCommand& command) {
  if (command.m_pCreateInfo.Value &&
      isBitSet(command.m_pCreateInfo.Value->flags,
               VK_BUFFER_CREATE_DESCRIPTOR_BUFFER_CAPTURE_REPLAY_BIT_EXT)) {
    VkPhysicalDeviceDescriptorBufferPropertiesEXT properties{};
    if (GetDescriptorBufferProperties(command.m_device.Value, properties)) {
      ValidateOpaqueCaptureDescriptorDataSize(command.m_pCreateInfo.OpaqueCaptureDescriptorDataSize,
                                              properties.bufferCaptureReplayDescriptorDataSize,
                                              "vkCreateBuffer");
    }
  }
}

void ReplayCustomizationLayer::Pre(vkCreateImageCommand& command) {
  if (!command.m_pCreateInfo.Value) {
    return;
  }

  if (isBitSet(command.m_pCreateInfo.Value->flags,
               VK_IMAGE_CREATE_DESCRIPTOR_BUFFER_CAPTURE_REPLAY_BIT_EXT)) {
    VkPhysicalDeviceDescriptorBufferPropertiesEXT properties{};
    if (GetDescriptorBufferProperties(command.m_device.Value, properties)) {
      ValidateOpaqueCaptureDescriptorDataSize(command.m_pCreateInfo.OpaqueCaptureDescriptorDataSize,
                                              properties.imageCaptureReplayDescriptorDataSize,
                                              "vkCreateImage");
    }
  }

  if (command.m_Return.Value == VK_SUCCESS &&
      isBitSet(command.m_pCreateInfo.Value->flags,
               VK_IMAGE_CREATE_DESCRIPTOR_HEAP_CAPTURE_REPLAY_BIT_EXT)) {
    VkPhysicalDeviceDescriptorHeapPropertiesEXT properties{};
    if (GetDescriptorHeapProperties(command.m_device.Value, properties) &&
        properties.imageCaptureReplayOpaqueDataSize > 0) {
      const auto* opaqueCreateInfo = static_cast<const VkOpaqueCaptureDataCreateInfoEXT*>(
          getPNextStructure(command.m_pCreateInfo.Value->pNext,
                            VK_STRUCTURE_TYPE_OPAQUE_CAPTURE_DATA_CREATE_INFO_EXT));
      GITS_ASSERT(opaqueCreateInfo && opaqueCreateInfo->pData,
                  "vkCreateImage: descriptor heap capture/replay flag is set but recorded opaque "
                  "capture data is missing.");
      ValidateOpaqueCaptureDataSize(opaqueCreateInfo->pData->size,
                                    properties.imageCaptureReplayOpaqueDataSize, "vkCreateImage");
    }
  }
}

void ReplayCustomizationLayer::Pre(vkCreateImageViewCommand& command) {
  if (command.m_pCreateInfo.Value &&
      isBitSet(command.m_pCreateInfo.Value->flags,
               VK_IMAGE_VIEW_CREATE_DESCRIPTOR_BUFFER_CAPTURE_REPLAY_BIT_EXT)) {
    VkPhysicalDeviceDescriptorBufferPropertiesEXT properties{};
    if (GetDescriptorBufferProperties(command.m_device.Value, properties)) {
      ValidateOpaqueCaptureDescriptorDataSize(command.m_pCreateInfo.OpaqueCaptureDescriptorDataSize,
                                              properties.imageViewCaptureReplayDescriptorDataSize,
                                              "vkCreateImageView");
    }
  }
}

void ReplayCustomizationLayer::Pre(vkCreateSamplerCommand& command) {
  if (command.m_pCreateInfo.Value &&
      isBitSet(command.m_pCreateInfo.Value->flags,
               VK_SAMPLER_CREATE_DESCRIPTOR_BUFFER_CAPTURE_REPLAY_BIT_EXT)) {
    VkPhysicalDeviceDescriptorBufferPropertiesEXT properties{};
    if (GetDescriptorBufferProperties(command.m_device.Value, properties)) {
      ValidateOpaqueCaptureDescriptorDataSize(command.m_pCreateInfo.OpaqueCaptureDescriptorDataSize,
                                              properties.samplerCaptureReplayDescriptorDataSize,
                                              "vkCreateSampler");
    }
  }
}

void ReplayCustomizationLayer::Pre(vkCreateAccelerationStructureKHRCommand& command) {
  if (command.m_pCreateInfo.Value &&
      isBitSet(command.m_pCreateInfo.Value->createFlags,
               VK_ACCELERATION_STRUCTURE_CREATE_DESCRIPTOR_BUFFER_CAPTURE_REPLAY_BIT_EXT)) {
    VkPhysicalDeviceDescriptorBufferPropertiesEXT properties{};
    if (GetDescriptorBufferProperties(command.m_device.Value, properties)) {
      ValidateOpaqueCaptureDescriptorDataSize(
          command.m_pCreateInfo.OpaqueCaptureDescriptorDataSize,
          properties.accelerationStructureCaptureReplayDescriptorDataSize,
          "vkCreateAccelerationStructureKHR");
    }
  }
}

void ReplayCustomizationLayer::Pre(vkCreateAccelerationStructure2KHRCommand& command) {
  if (command.m_pCreateInfo.Value &&
      isBitSet(command.m_pCreateInfo.Value->createFlags,
               VK_ACCELERATION_STRUCTURE_CREATE_DESCRIPTOR_BUFFER_CAPTURE_REPLAY_BIT_EXT)) {
    VkPhysicalDeviceDescriptorBufferPropertiesEXT properties{};
    if (GetDescriptorBufferProperties(command.m_device.Value, properties)) {
      ValidateOpaqueCaptureDescriptorDataSize(
          command.m_pCreateInfo.OpaqueCaptureDescriptorDataSize,
          properties.accelerationStructureCaptureReplayDescriptorDataSize,
          "vkCreateAccelerationStructure2KHR");
    }
  }
}

void ReplayCustomizationLayer::Post(vkGetDeviceQueueCommand& command) {
  m_Manager.GetSwapchainImageSyncService().TrackQueue(command.m_device.Value,
                                                      *command.m_pQueue.Value);
  m_Manager.GetDeviceDiagnosticService().TrackQueue(command.m_device.Value,
                                                    *command.m_pQueue.Value);
}

void ReplayCustomizationLayer::Post(vkGetDeviceQueue2Command& command) {
  m_Manager.GetSwapchainImageSyncService().TrackQueue(command.m_device.Value,
                                                      *command.m_pQueue.Value);
  m_Manager.GetDeviceDiagnosticService().TrackQueue(command.m_device.Value,
                                                    *command.m_pQueue.Value);
}

void ReplayCustomizationLayer::Post(vkCreateCommandPoolCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS && command.m_pCreateInfo.Value &&
      command.m_pCommandPool.Value) {
    m_Manager.GetDeviceDiagnosticService().TrackCommandPool(
        command.m_device.Value, *command.m_pCommandPool.Value,
        command.m_pCreateInfo.Value->queueFamilyIndex);
  }
}

void ReplayCustomizationLayer::Pre(vkDestroyCommandPoolCommand& command) {
  m_Manager.GetDeviceDiagnosticService().UntrackCommandPool(command.m_commandPool.Value);
  // Destroying a pool implicitly frees every command buffer allocated from it,
  // so drop their buffered event state too, mirroring legacy
  // vkDestroyCommandPool_SD (vulkanStateTracking.h:689-716).
  m_Manager.GetEventPendingSignalService().UntrackCommandPool(command.m_commandPool.Value);

  m_RayTracingService.OnPreDestroyCommandPool(command);
}

void ReplayCustomizationLayer::Post(vkAllocateCommandBuffersCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS && command.m_pAllocateInfo.Value &&
      command.m_pCommandBuffers.Value) {
    m_Manager.GetDeviceDiagnosticService().TrackCommandBuffers(
        command.m_device.Value, command.m_pAllocateInfo.Value->commandPool,
        command.m_pAllocateInfo.Value->commandBufferCount, command.m_pCommandBuffers.Value);
    for (uint32_t i = 0; i < command.m_pAllocateInfo.Value->commandBufferCount; ++i) {
      m_Manager.GetEventPendingSignalService().TrackCommandBuffer(
          command.m_pCommandBuffers.Value[i], command.m_pAllocateInfo.Value->commandPool);
    }

    m_RayTracingService.OnPostAllocateCommandBuffers(command);
  }
}

void ReplayCustomizationLayer::Pre(vkFreeCommandBuffersCommand& command) {
  m_Manager.GetDeviceDiagnosticService().UntrackCommandBuffers(command.m_commandBufferCount.Value,
                                                               command.m_pCommandBuffers.Value);
  if (command.m_pCommandBuffers.Value != nullptr) {
    for (uint32_t i = 0; i < command.m_commandBufferCount.Value; ++i) {
      m_Manager.GetEventPendingSignalService().UntrackCommandBuffer(
          command.m_pCommandBuffers.Value[i]);
    }

    m_RayTracingService.OnPreFreeCommandBuffers(command);
  }
}

// vkResetCommandPool/vkResetCommandBuffer discard whatever vkCmdSetEvent/
// vkCmdResetEvent effects were buffered for the affected command buffer(s)'
// previous contents (they must return to the initial state before they can be
// recorded again). Mirrors legacy vkResetCommandPool_SD/vkResetCommandBuffer_SD
// (vulkanStateTracking.h:679-687,2572-2588).
void ReplayCustomizationLayer::Post(vkResetCommandBufferCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Manager.GetEventPendingSignalService().ClearCommandBuffer(command.m_commandBuffer.Value);
    m_RayTracingService.OnPostResetCommandBuffer(command);
  }
}

void ReplayCustomizationLayer::Post(vkResetCommandPoolCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Manager.GetEventPendingSignalService().ResetCommandPool(command.m_commandPool.Value);
    m_RayTracingService.OnPostResetCommandPool(command);
  }
}

#ifdef VK_USE_PLATFORM_WIN32_KHR
void ReplayCustomizationLayer::Pre(vkCreateWin32SurfaceKHRCommand& command) {
  auto& windowService = m_Manager.GetWindowService();
  uint64_t currentHandle = windowService.GetCurrentWindowHandle(
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->hwnd));
  uint64_t currentInstance = windowService.GetCurrentInstance(
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->hinstance));
  if (currentHandle && currentInstance) {
    command.m_pCreateInfo.Value->hwnd = reinterpret_cast<HWND>(currentHandle);
    command.m_pCreateInfo.Value->hinstance = reinterpret_cast<HINSTANCE>(currentInstance);
  }
}
#endif

#ifdef VK_USE_PLATFORM_XLIB_KHR
void ReplayCustomizationLayer::Pre(vkCreateXlibSurfaceKHRCommand& command) {
  auto& windowService = m_Manager.GetWindowService();
  uint64_t currentDisplay = windowService.GetCurrentWindowHandle(
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->dpy));
  uint64_t currentWindow = windowService.GetCurrentInstance(
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->window));
  if (currentDisplay && currentWindow) {
    command.m_pCreateInfo.Value->dpy = reinterpret_cast<Display*>(currentDisplay);
    command.m_pCreateInfo.Value->window = reinterpret_cast<Window>(currentWindow);
  }
}

void ReplayCustomizationLayer::Pre(vkGetPhysicalDeviceXcbPresentationSupportKHRCommand& command) {
  command.m_Skip = true;
}
#endif

#ifdef VK_USE_PLATFORM_XCB_KHR
void ReplayCustomizationLayer::Pre(vkCreateXcbSurfaceKHRCommand& command) {
  auto& windowService = m_Manager.GetWindowService();
  uint64_t currentConnection = windowService.GetCurrentWindowHandle(
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->connection));
  uint64_t currentWindow =
      windowService.GetCurrentInstance(static_cast<uint64_t>(command.m_pCreateInfo.Value->window));
  if (currentConnection && currentWindow) {
    command.m_pCreateInfo.Value->connection =
        reinterpret_cast<xcb_connection_t*>(currentConnection);
    command.m_pCreateInfo.Value->window = static_cast<xcb_window_t>(currentWindow);
  }
}
#endif

#ifdef VK_USE_PLATFORM_WAYLAND_KHR
void ReplayCustomizationLayer::Pre(vkCreateWaylandSurfaceKHRCommand& command) {
  auto& windowService = m_Manager.GetWindowService();
  uint64_t currentDisplay = windowService.GetCurrentWindowHandle(
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->display));
  uint64_t currentWindow = windowService.GetCurrentInstance(
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->surface));
  if (currentDisplay && currentWindow) {
    command.m_pCreateInfo.Value->display = reinterpret_cast<wl_display*>(currentDisplay);
    command.m_pCreateInfo.Value->surface = reinterpret_cast<wl_surface*>(currentWindow);
  }
}
#endif

// Offscreen replay swapchain handling. The contract is: pre-acquire all
// swapchain images once, and never issue a real present.
void ReplayCustomizationLayer::Post(vkCreateSwapchainKHRCommand& command) {
  if (!Configurator::Get().common.player.renderOffscreen) {
    return;
  }
  if (command.m_Return.Value != VK_SUCCESS || command.m_pSwapchain.Value == nullptr) {
    return;
  }
  VkDevice device = command.m_device.Value;
  VkSwapchainKHR swapchain = *command.m_pSwapchain.Value;
  auto& dt = m_Manager.GetDeviceDispatchTable(device);

  uint32_t imageCount = 0;
  dt.vkGetSwapchainImagesKHR(device, swapchain, &imageCount, nullptr);
  // Acquire every image (no semaphore/fence). Offscreen replay never presents, so
  // the images are never released and stay valid for the whole replay.
  for (uint32_t i = 0; i < imageCount; ++i) {
    uint32_t imageIndex = 0;
    auto ret = dt.vkAcquireNextImageKHR(device, swapchain, 3000000000ULL, VK_NULL_HANDLE,
                                        VK_NULL_HANDLE, &imageIndex);
    if (ret != VK_SUCCESS && ret != VK_SUBOPTIMAL_KHR) {
      LOG_WARNING
          << "ReplayCustomizationLayer: renderOffscreen: vkAcquireNextImageKHR failed swapchain "
             "image "
          << i << " with return value " << ret;
    }
  }
}

void ReplayCustomizationLayer::Pre(vkQueuePresentKHRCommand& command) {
  if (!Configurator::Get().common.player.renderOffscreen) {
    return;
  }
  // Consume the present's wait semaphores with an empty submit (so downstream work
  // is not left blocked on them), then skip the real present.
  VkPresentInfoKHR* presentInfo = command.m_pPresentInfo.Value;
  if (presentInfo != nullptr && presentInfo->waitSemaphoreCount > 0 &&
      presentInfo->pWaitSemaphores != nullptr) {
    std::vector<VkPipelineStageFlags> waitStages(presentInfo->waitSemaphoreCount,
                                                 VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT);
    VkSubmitInfo submitInfo{};
    submitInfo.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submitInfo.waitSemaphoreCount = presentInfo->waitSemaphoreCount;
    submitInfo.pWaitSemaphores = presentInfo->pWaitSemaphores;
    submitInfo.pWaitDstStageMask = waitStages.data();
    m_Manager.GetDeviceDispatchTable(command.m_queue.Value)
        .vkQueueSubmit(command.m_queue.Value, 1, &submitInfo, VK_NULL_HANDLE);
    // Clear so any other layer (e.g. screenshots) does not wait on them again.
    presentInfo->waitSemaphoreCount = 0;
    presentInfo->pWaitSemaphores = nullptr;
  }
  command.m_Skip = true;
}

// The recorded size of a dedicated image allocation can be below what the replay driver requires
// (e.g. an image opened on an existing D3D allocation at capture time, which replay creates anew).
// Binding it would leave the end of the image without memory. Buffers are left alone - their size
// does not depend on layout.
#ifdef VK_USE_PLATFORM_WIN32_KHR
namespace {
HANDLE* ImportedMemoryHandle(const VkMemoryAllocateInfo* allocateInfo) {
  if (!allocateInfo) {
    return nullptr;
  }
  auto* info = const_cast<VkImportMemoryWin32HandleInfoKHR*>(
      static_cast<const VkImportMemoryWin32HandleInfoKHR*>(getPNextStructure(
          allocateInfo->pNext, VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR)));
  return info ? &info->handle : nullptr;
}
} // namespace
#endif // VK_USE_PLATFORM_WIN32_KHR

void ReplayCustomizationLayer::Pre(vkAllocateMemoryCommand& command) {
  auto* allocateInfo = command.m_pAllocateInfo.Value;
#ifdef VK_USE_PLATFORM_WIN32_KHR
  ReplaceImportedHandle(command.m_ThreadId, m_Manager.ExecuteCommands() && !command.m_Skip,
                        ImportedMemoryHandle(allocateInfo), "vkAllocateMemory", command.m_Key);
#endif
  if (!allocateInfo) {
    return;
  }
  auto* dedicated = static_cast<const VkMemoryDedicatedAllocateInfo*>(
      getPNextStructure(allocateInfo->pNext, VK_STRUCTURE_TYPE_MEMORY_DEDICATED_ALLOCATE_INFO));
  if (!dedicated || dedicated->image == VK_NULL_HANDLE) {
    return;
  }

  VkMemoryRequirements requirements{};
  m_Manager.GetDeviceDispatchTable(command.m_device.Value)
      .vkGetImageMemoryRequirements(command.m_device.Value, dedicated->image, &requirements);

  if (requirements.size > allocateInfo->allocationSize) {
    // A pinned allocation is recreated at its recorded address - growing it could overlap the next
    // pinned range.
    auto* captureAddress =
        static_cast<const VkMemoryOpaqueCaptureAddressAllocateInfo*>(getPNextStructure(
            allocateInfo->pNext, VK_STRUCTURE_TYPE_MEMORY_OPAQUE_CAPTURE_ADDRESS_ALLOCATE_INFO));
    if (captureAddress && captureAddress->opaqueCaptureAddress != 0) {
      LOG_WARNING << "Dedicated image allocation (key " << command.m_pMemory.Key << ") is "
                  << allocateInfo->allocationSize << " bytes but the replay driver requires "
                  << requirements.size
                  << " - not grown because the allocation is pinned to its capture address.";
    } else {
      LOG_INFO << "Dedicated image allocation (key " << command.m_pMemory.Key << ") grown from "
               << allocateInfo->allocationSize << " to " << requirements.size
               << " bytes - the replay driver requires more memory for the image than recorded.";
      allocateInfo->allocationSize = requirements.size;
    }
  }
  if ((requirements.memoryTypeBits & (1u << allocateInfo->memoryTypeIndex)) == 0) {
    LOG_WARNING << "Dedicated image allocation (key " << command.m_pMemory.Key
                << ") uses memory type " << allocateInfo->memoryTypeIndex
                << " which the replay driver does not allow for the image (allowed bits 0x"
                << std::hex << requirements.memoryTypeBits << std::dec << ").";
  }
}

void ReplayCustomizationLayer::Post(vkAllocateMemoryCommand& command) {
#ifdef VK_USE_PLATFORM_WIN32_KHR
  RestoreImportedHandle(ImportedMemoryHandle(command.m_pAllocateInfo.Value));
#endif
  if (command.m_Return.Value != VK_SUCCESS) {
    LOG_ERROR << "vkAllocateMemory (key " << command.m_pMemory.Key << ") failed with "
              << command.m_Return.Value << " - size "
              << command.m_pAllocateInfo.Value->allocationSize << ", memory type "
              << command.m_pAllocateInfo.Value->memoryTypeIndex << ".";
    return;
  }
  if (!command.m_pMemory.Value || *command.m_pMemory.Value == VK_NULL_HANDLE) {
    LOG_ERROR << "vkAllocateMemory (key " << command.m_pMemory.Key
              << ") returned VK_SUCCESS without a memory handle.";
    return;
  }
  m_Manager.GetMapTrackingService().StoreAllocationInfo(
      command.m_device.Key, command.m_pMemory.Key, command.m_pAllocateInfo.Value->allocationSize,
      command.m_pAllocateInfo.Value->memoryTypeIndex);
  ClearHostVisibleMemory(command);
}

void ReplayCustomizationLayer::ClearHostVisibleMemory(vkAllocateMemoryCommand& command) {
  const VkMemoryAllocateInfo& allocateInfo = *command.m_pAllocateInfo.Value;
  if (IsMemoryImport(allocateInfo.pNext)) {
    return;
  }
  DeviceMemoryInfo memoryInfo{};
  {
    std::lock_guard<std::mutex> lock(m_DeviceMemoryInfosMutex);
    auto it = m_DeviceMemoryInfos.find(command.m_device.Value);
    if (it == m_DeviceMemoryInfos.end()) {
      return;
    }
    memoryInfo = it->second;
  }
  const VkPhysicalDeviceMemoryProperties& properties = memoryInfo.MemoryProperties;
  if (allocateInfo.memoryTypeIndex >= properties.memoryTypeCount) {
    return;
  }
  const VkMemoryType& memoryType = properties.memoryTypes[allocateInfo.memoryTypeIndex];
  // The application cannot map memory with multiple instances either.
  if (!(memoryType.propertyFlags & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) ||
      HasMultipleInstances(allocateInfo, properties, memoryInfo.DeviceGroupSize)) {
    return;
  }

  VkDevice device = command.m_device.Value;
  VkDeviceMemory memory = *command.m_pMemory.Value;
  auto& dt = m_Manager.GetDeviceDispatchTable(device);
  void* data = nullptr;
  const auto error = [&](const char* operation, VkResult result) {
    std::ostringstream message;
    message << "Cannot replay memory (key " << command.m_pMemory.Key << ", "
            << allocateInfo.allocationSize << " bytes): " << operation << " the whole allocation "
            << "to zero it failed with " << result
            << ". The allocation starts zeroed in the recording, so pages the application reads "
               "before writing them would differ. Replay on a system with more free host "
               "memory.";
    return std::runtime_error(message.str());
  };
  VkResult result = dt.vkMapMemory(device, memory, 0, VK_WHOLE_SIZE, 0, &data);
  if (result != VK_SUCCESS) {
    throw error("mapping", result);
  }
  std::memset(data, 0, static_cast<size_t>(allocateInfo.allocationSize));
  if (!(memoryType.propertyFlags & VK_MEMORY_PROPERTY_HOST_COHERENT_BIT)) {
    VkMappedMemoryRange range{VK_STRUCTURE_TYPE_MAPPED_MEMORY_RANGE, nullptr, memory, 0,
                              VK_WHOLE_SIZE};
    result = dt.vkFlushMappedMemoryRanges(device, 1, &range);
  }
  dt.vkUnmapMemory(device, memory);
  if (result != VK_SUCCESS) {
    throw error("flushing", result);
  }
}

void ReplayCustomizationLayer::Post(vkFreeMemoryCommand& command) {
  stream::ExternalHandleService::Get().RemoveReplayedExports(
      stream::MakeObjectId(stream::VulkanObjectKind::DeviceMemory, command.m_memory.Key));
}

void ReplayCustomizationLayer::Post(vkDestroySemaphoreCommand& command) {
  stream::ExternalHandleService::Get().RemoveReplayedExports(
      stream::MakeObjectId(stream::VulkanObjectKind::Semaphore, command.m_semaphore.Key));
}

#ifdef VK_USE_PLATFORM_WIN32_KHR
void ReplayCustomizationLayer::Post(vkGetMemoryWin32HandleKHRCommand& command) {
  if (!m_Manager.ExecuteCommands() || command.m_Skip || command.m_Return.Value != VK_SUCCESS ||
      command.m_pGetWin32HandleInfo.HandleKeys.empty()) {
    return;
  }
  const auto owner = stream::MakeObjectId(stream::VulkanObjectKind::DeviceMemory,
                                          command.m_pGetWin32HandleInfo.HandleKeys[0]);
  stream::ExternalHandleService::Get().AddReplayedExport(
      owner, command.m_Key, *command.m_pHandle.Value,
      IsNtHandleType(command.m_pGetWin32HandleInfo.Value->handleType));
}

void ReplayCustomizationLayer::Post(vkGetSemaphoreWin32HandleKHRCommand& command) {
  if (!m_Manager.ExecuteCommands() || command.m_Skip || command.m_Return.Value != VK_SUCCESS ||
      command.m_pGetWin32HandleInfo.HandleKeys.empty()) {
    return;
  }
  const auto owner = stream::MakeObjectId(stream::VulkanObjectKind::Semaphore,
                                          command.m_pGetWin32HandleInfo.HandleKeys[0]);
  stream::ExternalHandleService::Get().AddReplayedExport(
      owner, command.m_Key, *command.m_pHandle.Value,
      IsNtHandleType(command.m_pGetWin32HandleInfo.Value->handleType));
}

void ReplayCustomizationLayer::Post(ImportedHandleMetaCommand& command) {
  std::lock_guard lock(m_ImportedExportKeysMutex);
  m_ImportedExportKeys[command.m_ThreadId] = command.m_ExportKey.Value;
  m_ImportedExportKeysCount.store(m_ImportedExportKeys.size(), std::memory_order_release);
}

namespace {
thread_local HANDLE tl_recordedImportHandle{};
} // namespace

void ReplayCustomizationLayer::ReplaceImportedHandle(
    uint32_t threadId, bool executed, HANDLE* handle, const char* command, uint64_t commandKey) {
  tl_recordedImportHandle = nullptr;
  // A thread that was given a key sees it here, whichever thread locks the mutex.
  if (m_ImportedExportKeysCount.load(std::memory_order_acquire) == 0) {
    return;
  }
  uint64_t exportKey = 0;
  {
    std::lock_guard lock(m_ImportedExportKeysMutex);
    if (const auto it = m_ImportedExportKeys.find(threadId); it != m_ImportedExportKeys.end()) {
      exportKey = it->second;
      m_ImportedExportKeys.erase(it);
      m_ImportedExportKeysCount.store(m_ImportedExportKeys.size(), std::memory_order_release);
    }
  }
  if (exportKey == 0 || !executed) {
    return;
  }
  // The recording gives the key of an export to the command that imports it, which follows.
  if (handle == nullptr) {
    throw std::runtime_error(std::string(command) + " (key " + std::to_string(commandKey) +
                             ") follows the export key of command " + std::to_string(exportKey) +
                             " but imports no Windows handle");
  }
  void* replayed = stream::ExternalHandleService::Get().GetReplayedExport(exportKey);
  if (replayed == nullptr) {
    throw std::runtime_error(std::string(command) + " (key " + std::to_string(commandKey) +
                             ") imports a handle of command " + std::to_string(exportKey) +
                             ", which did not export one in this replay");
  }
  tl_recordedImportHandle = *handle;
  *handle = replayed;
}

void ReplayCustomizationLayer::RestoreImportedHandle(HANDLE* handle) {
  if (tl_recordedImportHandle != nullptr && handle != nullptr) {
    *handle = tl_recordedImportHandle;
  }
  tl_recordedImportHandle = nullptr;
}

void ReplayCustomizationLayer::Pre(vkImportSemaphoreWin32HandleKHRCommand& command) {
  VkImportSemaphoreWin32HandleInfoKHR* info = command.m_pImportSemaphoreWin32HandleInfo.Value;
  ReplaceImportedHandle(command.m_ThreadId, m_Manager.ExecuteCommands() && !command.m_Skip,
                        info ? &info->handle : nullptr, "vkImportSemaphoreWin32HandleKHR",
                        command.m_Key);
}

void ReplayCustomizationLayer::Post(vkImportSemaphoreWin32HandleKHRCommand& command) {
  VkImportSemaphoreWin32HandleInfoKHR* info = command.m_pImportSemaphoreWin32HandleInfo.Value;
  RestoreImportedHandle(info ? &info->handle : nullptr);
}
#endif
void ReplayCustomizationLayer::Pre(vkFreeMemoryCommand& command) {}

void ReplayCustomizationLayer::Post(vkBindBufferMemoryCommand& command) {}

void ReplayCustomizationLayer::Post(vkBindBufferMemory2Command& command) {}

void ReplayCustomizationLayer::Post(vkBindBufferMemory2KHRCommand& command) {}

void ReplayCustomizationLayer::Post(vkMapMemoryCommand& command) {
  m_Manager.GetMapTrackingService().StoreData(command.m_device.Key, command.m_memory.Key,
                                              command.m_ppData.Data, command.m_offset.Value,
                                              command.m_size.Value);
}

void ReplayCustomizationLayer::Pre(vkUnmapMemoryCommand& command) {
  m_Manager.GetMapTrackingService().RemoveData(command.m_device.Key, command.m_memory.Key);
}

void ReplayCustomizationLayer::Post(vkMapMemory2Command& command) {
  m_Manager.GetMapTrackingService().StoreData(
      command.m_device.Key, command.m_pMemoryMapInfo.HandleKeys[0], command.m_ppData.Data,
      command.m_pMemoryMapInfo.Value->offset, command.m_pMemoryMapInfo.Value->size);
}

void ReplayCustomizationLayer::Post(vkMapMemory2KHRCommand& command) {
  m_Manager.GetMapTrackingService().StoreData(
      command.m_device.Key, command.m_pMemoryMapInfo.HandleKeys[0], command.m_ppData.Data,
      command.m_pMemoryMapInfo.Value->offset, command.m_pMemoryMapInfo.Value->size);
}

void ReplayCustomizationLayer::Pre(vkUnmapMemory2Command& command) {
  m_Manager.GetMapTrackingService().RemoveData(command.m_device.Key,
                                               command.m_pMemoryUnmapInfo.HandleKeys[0]);
}

void ReplayCustomizationLayer::Pre(vkUnmapMemory2KHRCommand& command) {
  m_Manager.GetMapTrackingService().RemoveData(command.m_device.Key,
                                               command.m_pMemoryUnmapInfo.HandleKeys[0]);
}

// vkGetFenceStatus

void ReplayCustomizationLayer::Pre(vkGetFenceStatusCommand& command) {
  tl_recorderReturnValue = command.m_Return.Value;
}

void ReplayCustomizationLayer::Post(vkGetFenceStatusCommand& command) {
  // Catch-up only when the recording observed VK_SUCCESS, the live device says
  // otherwise, AND the fence actually has a pending signal.  The pending guard
  // mirrors legacy (vulkanPlayerRunWrap.h:1000-1001): a fence with no pending
  // signal (its signalling submit was before the subcapture cut, or it was
  // reset and not resubmitted) will never become signalled in this replay
  // range, so we must not wait on it -- doing so either deadlocks or stalls on
  // every one of this stream's thousands of polls.
  if (command.m_Return.Value != VK_SUCCESS && command.m_Return.Value != tl_recorderReturnValue &&
      m_Manager.GetFencePendingSignalService().IsPending(command.m_fence.Value)) {
    auto& dispatchTable = m_Manager.GetDeviceDispatchTable(command.m_device.Value);
    VkFence fence = command.m_fence.Value;
    // The fence has a pending signal, so it will become signalled; wait
    // indefinitely then re-query, exactly matching legacy
    // vkGetFenceStatus_WRAPRUN (vulkanPlayerRunWrap.h:1002-1004).
    dispatchTable.vkWaitForFences(command.m_device.Value, 1, &fence, VK_TRUE, UINT64_MAX);
    command.m_Return.Value = dispatchTable.vkGetFenceStatus(command.m_device.Value, fence);
  }
}

// vkGetEventStatus

void ReplayCustomizationLayer::Pre(vkGetEventStatusCommand& command) {
  tl_recorderReturnValue = command.m_Return.Value;
}

void ReplayCustomizationLayer::Post(vkGetEventStatusCommand& command) {
  // Only wait on events that have a pending signal, mirroring legacy
  // vkGetEventStatus_WRAPRUN's eventUsed guard (vulkanPlayerRunWrap.h:1012-1013).
  // An event with no pending signal (its setting vkSetEvent/vkCmdSetEvent lies
  // before the replay range, or it was reset and not re-set) will never become
  // set in this replay range, so waiting on it spins forever.
  while (command.m_Return.Value != VK_EVENT_SET &&
         command.m_Return.Value != tl_recorderReturnValue &&
         m_Manager.GetEventPendingSignalService().IsPending(command.m_event.Value)) {
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    auto& dispatchTable = m_Manager.GetDeviceDispatchTable(command.m_device.Value);
    command.m_Return.Value =
        dispatchTable.vkGetEventStatus(command.m_device.Value, command.m_event.Value);
  }
}

// Per-event pending-signal tracking is owned by EventPendingSignalService; the
// handlers below simply feed it the signalling/reset events. Events always
// start unsignalled (Vulkan has no VK_EVENT_CREATE_SIGNALED_BIT equivalent to
// VK_FENCE_CREATE_SIGNALED_BIT), so vkCreateEvent needs no handler here.

void ReplayCustomizationLayer::Post(vkSetEventCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Manager.GetEventPendingSignalService().MarkPending(command.m_event.Value);
  }
}

void ReplayCustomizationLayer::Post(vkResetEventCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Manager.GetEventPendingSignalService().ClearPending(command.m_event.Value);
  }
}

// Drop tracking on destroy so a recycled VkEvent handle does not inherit stale
// pending state.
void ReplayCustomizationLayer::Post(vkDestroyEventCommand& command) {
  m_Manager.GetEventPendingSignalService().ClearPending(command.m_event.Value);
}

// (Re-)recording a command buffer discards whatever vkCmdSetEvent/vkCmdResetEvent
// effects were buffered for its previous contents (it must be in the initial
// state to begin, so nothing buffered here can be applied again via submit).
void ReplayCustomizationLayer::Pre(vkBeginCommandBufferCommand& command) {
  m_Manager.GetEventPendingSignalService().ClearCommandBuffer(command.m_commandBuffer.Value);
  m_RayTracingService.OnPreBeginCommandBuffer(command);
}

// vkCmdSetEvent/vkCmdResetEvent (and the 2/2KHR variants) only take effect once
// the command buffer they were recorded into is submitted, so buffer the net
// effect per event instead of updating the pending set directly (applied from
// Post(vkQueueSubmit*) via ApplySubmittedCommandBufferEventStates). Mirrors
// legacy CommandBufferState::eventStatesAfterSubmit
// (vulkanPlayerRunWrap.h:3120-3230).
void ReplayCustomizationLayer::Post(vkCmdSetEventCommand& command) {
  m_Manager.GetEventPendingSignalService().RecordCmdEvent(command.m_commandBuffer.Value,
                                                          command.m_event.Value, true);
}

void ReplayCustomizationLayer::Post(vkCmdSetEvent2Command& command) {
  m_Manager.GetEventPendingSignalService().RecordCmdEvent(command.m_commandBuffer.Value,
                                                          command.m_event.Value, true);
}

void ReplayCustomizationLayer::Post(vkCmdSetEvent2KHRCommand& command) {
  m_Manager.GetEventPendingSignalService().RecordCmdEvent(command.m_commandBuffer.Value,
                                                          command.m_event.Value, true);
}

void ReplayCustomizationLayer::Post(vkCmdResetEventCommand& command) {
  m_Manager.GetEventPendingSignalService().RecordCmdEvent(command.m_commandBuffer.Value,
                                                          command.m_event.Value, false);
}

void ReplayCustomizationLayer::Post(vkCmdResetEvent2Command& command) {
  m_Manager.GetEventPendingSignalService().RecordCmdEvent(command.m_commandBuffer.Value,
                                                          command.m_event.Value, false);
}

void ReplayCustomizationLayer::Post(vkCmdResetEvent2KHRCommand& command) {
  m_Manager.GetEventPendingSignalService().RecordCmdEvent(command.m_commandBuffer.Value,
                                                          command.m_event.Value, false);
}

// A secondary command buffer cannot be submitted directly - its commands only
// take effect through the primary that executes it via vkCmdExecuteCommands -
// so fold each secondary's buffered vkCmdSetEvent/vkCmdResetEvent net effects
// into the primary here. Mirrors legacy vkCmdExecuteCommands_SD
// (vulkanStateTracking.h:4205-4247).
void ReplayCustomizationLayer::Post(vkCmdExecuteCommandsCommand& command) {
  auto& eventService = m_Manager.GetEventPendingSignalService();
  for (uint32_t i = 0; i < command.m_commandBufferCount.Value; ++i) {
    eventService.MergeCommandBuffer(command.m_commandBuffer.Value,
                                    command.m_pCommandBuffers.Value[i]);
  }
}

void ReplayCustomizationLayer::ApplySubmittedCommandBufferEventStates(const VkSubmitInfo* pSubmits,
                                                                      uint32_t submitCount) {
  if (pSubmits == nullptr) {
    return;
  }
  auto& eventService = m_Manager.GetEventPendingSignalService();
  for (uint32_t i = 0; i < submitCount; ++i) {
    for (uint32_t c = 0; c < pSubmits[i].commandBufferCount; ++c) {
      eventService.ApplyCommandBuffer(pSubmits[i].pCommandBuffers[c]);
    }
  }
}

void ReplayCustomizationLayer::ApplySubmittedCommandBufferEventStates(const VkSubmitInfo2* pSubmits,
                                                                      uint32_t submitCount) {
  if (pSubmits == nullptr) {
    return;
  }
  auto& eventService = m_Manager.GetEventPendingSignalService();
  for (uint32_t i = 0; i < submitCount; ++i) {
    for (uint32_t c = 0; c < pSubmits[i].commandBufferInfoCount; ++c) {
      eventService.ApplyCommandBuffer(pSubmits[i].pCommandBufferInfos[c].commandBuffer);
    }
  }
}

// vkGetSemaphoreCounterValue

void ReplayCustomizationLayer::Pre(vkGetSemaphoreCounterValueCommand& command) {
  tl_recorderReturnValue = command.m_Return.Value;
  tl_recorderSemaphoreCounterValue =
      (command.m_pValue.Value != nullptr) ? *command.m_pValue.Value : 0;
}

void ReplayCustomizationLayer::Post(vkGetSemaphoreCounterValueCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS || tl_recorderReturnValue != VK_SUCCESS) {
    return;
  }
  uint64_t currentValue = (command.m_pValue.Value != nullptr) ? *command.m_pValue.Value : 0;
  if (currentValue < tl_recorderSemaphoreCounterValue) {
    VkSemaphore semaphore = command.m_semaphore.Value;
    VkSemaphoreWaitInfo waitInfo{};
    waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    waitInfo.pNext = nullptr;
    waitInfo.flags = 0;
    waitInfo.semaphoreCount = 1;
    waitInfo.pSemaphores = &semaphore;
    waitInfo.pValues = &tl_recorderSemaphoreCounterValue;
    auto& dispatchTable = m_Manager.GetDeviceDispatchTable(command.m_device.Value);
    dispatchTable.vkWaitSemaphores(command.m_device.Value, &waitInfo, 0xFFFFFFFFFFFFFFFF);
  }
}

// vkGetSemaphoreCounterValueKHR

void ReplayCustomizationLayer::Pre(vkGetSemaphoreCounterValueKHRCommand& command) {
  tl_recorderReturnValue = command.m_Return.Value;
  tl_recorderSemaphoreCounterValue =
      (command.m_pValue.Value != nullptr) ? *command.m_pValue.Value : 0;
}

void ReplayCustomizationLayer::Post(vkGetSemaphoreCounterValueKHRCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS || tl_recorderReturnValue != VK_SUCCESS) {
    return;
  }
  uint64_t currentValue = (command.m_pValue.Value != nullptr) ? *command.m_pValue.Value : 0;
  if (currentValue < tl_recorderSemaphoreCounterValue) {
    VkSemaphore semaphore = command.m_semaphore.Value;
    VkSemaphoreWaitInfo waitInfo{};
    waitInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_WAIT_INFO;
    waitInfo.pNext = nullptr;
    waitInfo.flags = 0;
    waitInfo.semaphoreCount = 1;
    waitInfo.pSemaphores = &semaphore;
    waitInfo.pValues = &tl_recorderSemaphoreCounterValue;
    auto& dispatchTable = m_Manager.GetDeviceDispatchTable(command.m_device.Value);
    dispatchTable.vkWaitSemaphoresKHR(command.m_device.Value, &waitInfo, 0xFFFFFFFFFFFFFFFF);
  }
}

// vkGetQueryPoolResults

void ReplayCustomizationLayer::Pre(vkGetQueryPoolResultsCommand& command) {
  tl_recorderReturnValue = command.m_Return.Value;
}

void ReplayCustomizationLayer::Post(vkGetQueryPoolResultsCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS && command.m_Return.Value != tl_recorderReturnValue) {
    auto& dispatchTable = m_Manager.GetDeviceDispatchTable(command.m_device.Value);
    dispatchTable.vkDeviceWaitIdle(command.m_device.Value);
  }
}

// vkWaitForFences

void ReplayCustomizationLayer::Pre(vkWaitForFencesCommand& command) {
  tl_recorderReturnValue = command.m_Return.Value;
}

void ReplayCustomizationLayer::Post(vkWaitForFencesCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS && command.m_Return.Value != tl_recorderReturnValue) {
    // Only wait on fences that have a pending signal, mirroring legacy
    // vkWaitForFences_WRAPRUN which filters the array on fenceUsed
    // (vulkanPlayerRunWrap.h:1420-1425).  Fences with no pending signal will
    // never become signalled in this replay range; waiting on them deadlocks /
    // stalls, so they are dropped from the catch-up wait.
    std::vector<VkFence> pending;
    for (uint32_t i = 0; i < command.m_pFences.Size; ++i) {
      if (m_Manager.GetFencePendingSignalService().IsPending(command.m_pFences.Value[i])) {
        pending.push_back(command.m_pFences.Value[i]);
      }
    }
    if (pending.empty()) {
      // Nothing to wait for: adopt the recorded return value (legacy leaves
      // recRetVal untouched when the filtered array is empty).
      command.m_Return.Value = tl_recorderReturnValue;
      return;
    }
    // The pending subset will become signalled; wait indefinitely on it then
    // replay the original wait, exactly matching legacy vkWaitForFences_WRAPRUN
    // (vulkanPlayerRunWrap.h:1426-1433).
    auto& dispatchTable = m_Manager.GetDeviceDispatchTable(command.m_device.Value);
    dispatchTable.vkWaitForFences(command.m_device.Value, static_cast<uint32_t>(pending.size()),
                                  pending.data(), VK_TRUE, UINT64_MAX);
    command.m_Return.Value = dispatchTable.vkWaitForFences(
        command.m_device.Value, command.m_pFences.Size, command.m_pFences.Value,
        command.m_waitAll.Value, command.m_timeout.Value);
  }
}

// vkWaitSemaphores

void ReplayCustomizationLayer::Pre(vkWaitSemaphoresCommand& command) {
  tl_recorderReturnValue = command.m_Return.Value;
}

void ReplayCustomizationLayer::Post(vkWaitSemaphoresCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS && command.m_Return.Value != tl_recorderReturnValue) {
    auto& dispatchTable = m_Manager.GetDeviceDispatchTable(command.m_device.Value);
    dispatchTable.vkWaitSemaphores(command.m_device.Value, command.m_pWaitInfo.Value,
                                   0xFFFFFFFFFFFFFFFF);
    command.m_Return.Value = dispatchTable.vkWaitSemaphores(
        command.m_device.Value, command.m_pWaitInfo.Value, command.m_timeout.Value);
  }
}

// vkWaitSemaphoresKHR

void ReplayCustomizationLayer::Pre(vkWaitSemaphoresKHRCommand& command) {
  tl_recorderReturnValue = command.m_Return.Value;
}

void ReplayCustomizationLayer::Post(vkWaitSemaphoresKHRCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS && command.m_Return.Value != tl_recorderReturnValue) {
    auto& dispatchTable = m_Manager.GetDeviceDispatchTable(command.m_device.Value);
    dispatchTable.vkWaitSemaphoresKHR(command.m_device.Value, command.m_pWaitInfo.Value,
                                      0xFFFFFFFFFFFFFFFF);
    command.m_Return.Value = dispatchTable.vkWaitSemaphoresKHR(
        command.m_device.Value, command.m_pWaitInfo.Value, command.m_timeout.Value);
  }
}

// vkCreateDebugUtilsMessengerEXT / vkCreateDebugReportCallbackEXT
//
// The captured pCreateInfo holds a pfnUserCallback/pfnCallback pointing into the
// recording process' address space (for some apps, JIT-compiled code). Replayed
// verbatim, the loader/driver would jump to a now-invalid address and crash.
// Replace it with a GITS-owned callback that forwards the message to the GITS
// log (mirroring gfxreconstruct): the messenger stays functional so driver/layer
// diagnostics are still surfaced during replay, but always points at valid,
// replay-process code. pUserData is intentionally left untouched and unused --
// the callback logs through the global GITS logger, so the captured (now
// meaningless) pUserData value is never dereferenced.
//
// With Common.Shared.Validation.Enabled, the ValidationLayerService messenger
// already reports every validation layer message, so these callbacks do not log
// to avoid reporting each message twice.

VKAPI_ATTR VkBool32 VKAPI_CALL
debugUtilsMessengerLogCallback(VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
                               VkDebugUtilsMessageTypeFlagsEXT /*messageType*/,
                               const VkDebugUtilsMessengerCallbackDataEXT* pCallbackData,
                               void* /*pUserData*/) {
  if (Configurator::Get().common.shared.validation.enabled) {
    return VK_FALSE;
  }
  const char* message = (pCallbackData && pCallbackData->pMessage) ? pCallbackData->pMessage : "";
  if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT) {
    LOG_ERROR << "Vulkan debug messenger: " << message;
  } else if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT) {
    LOG_WARNING << "Vulkan debug messenger: " << message;
  } else if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT) {
    LOG_INFO << "Vulkan debug messenger: " << message;
  } else {
    LOG_TRACE << "Vulkan debug messenger: " << message;
  }
  return VK_FALSE;
}

void ReplayCustomizationLayer::Pre(vkCreateDebugUtilsMessengerEXTCommand& command) {
  if (command.m_pCreateInfo.Value) {
    command.m_pCreateInfo.Value->pfnUserCallback = debugUtilsMessengerLogCallback;
  }
}

VKAPI_ATTR VkBool32 VKAPI_CALL debugReportLogCallback(VkDebugReportFlagsEXT flags,
                                                      VkDebugReportObjectTypeEXT /*objectType*/,
                                                      uint64_t /*object*/,
                                                      size_t /*location*/,
                                                      int32_t /*messageCode*/,
                                                      const char* pLayerPrefix,
                                                      const char* pMessage,
                                                      void* /*pUserData*/) {
  if (Configurator::Get().common.shared.validation.enabled) {
    return VK_FALSE;
  }
  const char* prefix = pLayerPrefix ? pLayerPrefix : "";
  const char* message = pMessage ? pMessage : "";
  if (flags & VK_DEBUG_REPORT_ERROR_BIT_EXT) {
    LOG_ERROR << "Vulkan debug report [" << prefix << "]: " << message;
  } else if (flags &
             (VK_DEBUG_REPORT_WARNING_BIT_EXT | VK_DEBUG_REPORT_PERFORMANCE_WARNING_BIT_EXT)) {
    LOG_WARNING << "Vulkan debug report [" << prefix << "]: " << message;
  } else if (flags & VK_DEBUG_REPORT_INFORMATION_BIT_EXT) {
    LOG_INFO << "Vulkan debug report [" << prefix << "]: " << message;
  } else {
    LOG_TRACE << "Vulkan debug report [" << prefix << "]: " << message;
  }
  return VK_FALSE;
}

void ReplayCustomizationLayer::Pre(vkCreateDebugReportCallbackEXTCommand& command) {
  if (command.m_pCreateInfo.Value) {
    command.m_pCreateInfo.Value->pfnCallback = debugReportLogCallback;
  }
}

// An application may embed a VkDebugUtilsMessengerCreateInfoEXT (or the older
// VkDebugReportCallbackCreateInfoEXT) directly in the VkInstanceCreateInfo
// pNext chain so the driver emits diagnostics during vkCreateInstance /
// vkDestroyInstance themselves, before any standalone messenger exists. Its
// pfnUserCallback/pfnCallback is a raw pointer into the recording process'
// address space (for some apps, JIT-compiled code), captured verbatim. Replayed
// as-is, the loader walks the chain during vkCreateInstance and jumps to a now-
// invalid address, crashing with an execute access violation. The standalone
// vkCreateDebugUtilsMessengerEXT / vkCreateDebugReportCallbackEXT paths are
// already redirected above; do the same for every messenger / report struct in
// the pNext chain (an app may chain more than one) by pointing each callback at
// the GITS logging stub.  This only ever rewrites callbacks the app already set
// up -- nothing is installed when the app used no debug messenger, so it is a
// no-op for the common case and adds no per-call overhead (it runs once, at
// instance creation).
static void RedirectDebugCallbacksInPNext(const void* pNext) {
  auto* node = static_cast<VkBaseOutStructure*>(const_cast<void*>(pNext));
  while (node) {
    switch (node->sType) {
    case VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT:
      reinterpret_cast<VkDebugUtilsMessengerCreateInfoEXT*>(node)->pfnUserCallback =
          debugUtilsMessengerLogCallback;
      break;
    case VK_STRUCTURE_TYPE_DEBUG_REPORT_CALLBACK_CREATE_INFO_EXT:
      reinterpret_cast<VkDebugReportCallbackCreateInfoEXT*>(node)->pfnCallback =
          debugReportLogCallback;
      break;
    default:
      break;
    }
    node = node->pNext;
  }
}

#if !defined(VK_USE_PLATFORM_WIN32_KHR) && defined(VK_USE_PLATFORM_XLIB_KHR)
// Streams recorded on Windows enable Win32-only extensions. Win32 surfaces are replayed as Xlib
// surfaces (see vkCreateWin32SurfaceKHRAsXlibRunner), the other Win32 extensions are dropped.
// The extension name macros come from vulkan_win32.h, which is only included on Windows.
namespace {
const std::vector<std::string> WIN32_DEVICE_EXTENSIONS = {
    "VK_KHR_external_memory_win32", "VK_KHR_external_semaphore_win32",
    "VK_KHR_external_fence_win32",  "VK_KHR_win32_keyed_mutex",
    "VK_NV_external_memory_win32",  "VK_NV_win32_keyed_mutex",
    "VK_EXT_full_screen_exclusive"};
constexpr const char* WIN32_SURFACE_EXTENSION_NAME = "VK_KHR_win32_surface";

thread_local std::vector<const char*> tl_instancePlatformExtensionNames;
thread_local std::vector<const char*> tl_devicePlatformExtensionNames;

void ReplaceWin32SurfaceExtension(VkInstanceCreateInfo* createInfo) {
  const char* const* names = createInfo->ppEnabledExtensionNames;
  const auto begin = names;
  const auto end = names + createInfo->enabledExtensionCount;
  auto isName = [](const char* expected) {
    return [expected](const char* name) { return name && std::strcmp(name, expected) == 0; };
  };
  if (names == nullptr || std::none_of(begin, end, isName(WIN32_SURFACE_EXTENSION_NAME))) {
    return;
  }
  const bool hasXlib = std::any_of(begin, end, isName(VK_KHR_XLIB_SURFACE_EXTENSION_NAME));
  tl_instancePlatformExtensionNames.clear();
  for (auto it = begin; it != end; ++it) {
    if (!isName(WIN32_SURFACE_EXTENSION_NAME)(*it)) {
      tl_instancePlatformExtensionNames.push_back(*it);
    } else if (!hasXlib) {
      tl_instancePlatformExtensionNames.push_back(VK_KHR_XLIB_SURFACE_EXTENSION_NAME);
    }
  }
  createInfo->enabledExtensionCount =
      static_cast<uint32_t>(tl_instancePlatformExtensionNames.size());
  createInfo->ppEnabledExtensionNames = tl_instancePlatformExtensionNames.data();
  LOG_INFO << "ReplayCustomization: enabled " << VK_KHR_XLIB_SURFACE_EXTENSION_NAME
           << " instead of " << WIN32_SURFACE_EXTENSION_NAME << " during vkCreateInstance.";
}
} // namespace
#endif

void ReplayCustomizationLayer::Pre(vkCreateInstanceCommand& command) {
  if (command.m_pCreateInfo.Value) {
    SnapshotPNextChain(command.m_pCreateInfo.Value);
    RedirectDebugCallbacksInPNext(command.m_pCreateInfo.Value->pNext);

    // Drop layers and extensions the user asked to suppress from the recorded
    // instance so the driver does not try to load them on this machine.
    VkInstanceCreateInfo* createInfo = command.m_pCreateInfo.Value;
    const auto& vulkanShared = Configurator::Get().vulkan.shared;

    const uint32_t removedLayers = RemoveSuppressedNames(
        Configurator::Get().vulkan.player.suppressLayers, createInfo->enabledLayerCount,
        createInfo->ppEnabledLayerNames, tl_instanceLayerNames);
    if (removedLayers > 0) {
      LOG_INFO << "ReplayCustomization: suppressed " << removedLayers
               << " instance layer(s) during vkCreateInstance.";
    }

    const uint32_t removedExtensions =
        RemoveSuppressedNames(vulkanShared.suppressExtensions, createInfo->enabledExtensionCount,
                              createInfo->ppEnabledExtensionNames, tl_instanceExtensionNames);
    if (removedExtensions > 0) {
      LOG_INFO << "ReplayCustomization: suppressed " << removedExtensions
               << " instance extension(s) during vkCreateInstance.";
    }
#if !defined(VK_USE_PLATFORM_WIN32_KHR) && defined(VK_USE_PLATFORM_XLIB_KHR)
    ReplaceWin32SurfaceExtension(createInfo);
#endif

    // After layer suppression and SnapshotPNextChain, so the layer is kept and Post restores pNext.
    m_Manager.GetValidationLayerService().PrepareInstanceCreate(createInfo);
  }
}

void ReplayCustomizationLayer::Pre(vkCreateDeviceCommand& command) {
  if (command.m_pCreateInfo.Value) {
    // Device-level layers were deprecated in Vulkan 1.0.13, so only extensions
    // are stripped from the recorded device here.
    VkDeviceCreateInfo* createInfo = command.m_pCreateInfo.Value;
    const auto& vulkanShared = Configurator::Get().vulkan.shared;

    const uint32_t removedExtensions =
        RemoveSuppressedNames(vulkanShared.suppressExtensions, createInfo->enabledExtensionCount,
                              createInfo->ppEnabledExtensionNames, tl_deviceExtensionNames);
    if (removedExtensions > 0) {
      LOG_INFO << "ReplayCustomization: suppressed " << removedExtensions
               << " device extension(s) during vkCreateDevice.";
    }
#if !defined(VK_USE_PLATFORM_WIN32_KHR) && defined(VK_USE_PLATFORM_XLIB_KHR)
    const uint32_t removedWin32Extensions =
        RemoveSuppressedNames(WIN32_DEVICE_EXTENSIONS, createInfo->enabledExtensionCount,
                              createInfo->ppEnabledExtensionNames, tl_devicePlatformExtensionNames);
    if (removedWin32Extensions > 0) {
      LOG_INFO << "ReplayCustomization: dropped " << removedWin32Extensions
               << " Win32-only device extension(s) during vkCreateDevice.";
    }
#endif

    m_Manager.GetDeviceDiagnosticService().PrepareDeviceCreate(command.m_physicalDevice.Value,
                                                               createInfo);

    const auto& suppressedFeatures = vulkanShared.suppressPhysicalDeviceFeatures;
    if (!suppressedFeatures.empty()) {
      auto suppressFeature = [&](const char* structureName, const char* featureName,
                                 VkBool32& value) {
        if (value != VK_FALSE &&
            std::any_of(suppressedFeatures.begin(), suppressedFeatures.end(),
                        [&](const std::string& selector) {
                          return MatchesPhysicalDeviceFeature(selector, structureName, featureName);
                        })) {
          LOG_WARNING << "ReplayCustomization: suppressing enabled physical device feature "
                      << structureName << "." << featureName
                      << " during vkCreateDevice; replay may be invalid.";
          value = VK_FALSE;
        }
      };
      if (createInfo->pEnabledFeatures) {
        VisitPhysicalDeviceFeatures(
            *const_cast<VkPhysicalDeviceFeatures*>(createInfo->pEnabledFeatures), suppressFeature);
      }
      VisitPhysicalDeviceFeatureChain(const_cast<void*>(createInfo->pNext), suppressFeature);
    }

    m_RayTracingService.OnPreCreateDevice(command);
  }
}

// vkCreateDescriptorUpdateTemplate / KHR

void ReplayCustomizationLayer::Post(vkCreateDescriptorUpdateTemplateCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS) {
    return;
  }
  m_Manager.GetDescriptorUpdateTemplateService().StoreTemplate(
      *command.m_pDescriptorUpdateTemplate.Value, command.m_pCreateInfo.Value);
}

void ReplayCustomizationLayer::Post(vkCreateDescriptorUpdateTemplateKHRCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS) {
    return;
  }
  m_Manager.GetDescriptorUpdateTemplateService().StoreTemplate(
      *command.m_pDescriptorUpdateTemplate.Value, command.m_pCreateInfo.Value);
}

void ReplayCustomizationLayer::Pre(vkDestroyDescriptorUpdateTemplateCommand& command) {
  m_Manager.GetDescriptorUpdateTemplateService().RemoveTemplate(
      command.m_descriptorUpdateTemplate.Value);
}

void ReplayCustomizationLayer::Pre(vkDestroyDescriptorUpdateTemplateKHRCommand& command) {
  m_Manager.GetDescriptorUpdateTemplateService().RemoveTemplate(
      command.m_descriptorUpdateTemplate.Value);
}

// vkUpdateDescriptorSetWithTemplate / KHR

void ReplayCustomizationLayer::Pre(vkUpdateDescriptorSetWithTemplateCommand& command) {
  m_Manager.GetDescriptorUpdateTemplateService().RemapHandles(
      command.m_descriptorUpdateTemplate.Value, command.m_pData);
}

void ReplayCustomizationLayer::Pre(vkUpdateDescriptorSetWithTemplateKHRCommand& command) {
  m_Manager.GetDescriptorUpdateTemplateService().RemapHandles(
      command.m_descriptorUpdateTemplate.Value, command.m_pData);
}

// vkCmdPushDescriptorSetWithTemplate / KHR

void ReplayCustomizationLayer::Pre(vkCmdPushDescriptorSetWithTemplateCommand& command) {
  m_Manager.GetDescriptorUpdateTemplateService().RemapHandles(
      command.m_descriptorUpdateTemplate.Value, command.m_pData);
}

void ReplayCustomizationLayer::Pre(vkCmdPushDescriptorSetWithTemplateKHRCommand& command) {
  m_Manager.GetDescriptorUpdateTemplateService().RemapHandles(
      command.m_descriptorUpdateTemplate.Value, command.m_pData);
}

void ReplayCustomizationLayer::Post(vkCmdBindPipelineCommand& command) {
  if (SkipTraceRays()) {
    return;
  }

  m_RayTracingService.OnPostBindPipeline(command);
}

void ReplayCustomizationLayer::Post(vkCmdPushConstantsCommand& command) {
  if (SkipTraceRays()) {
    return;
  }

  m_RayTracingService.OnPostPushConstants(command);
}

void ReplayCustomizationLayer::Pre(vkCreateGraphicsPipelinesCommand& command) {
  for (uint32_t i = 0; i < command.m_createInfoCount.Value; ++i) {
    auto* pCreateInfo = &command.m_pCreateInfos.Value[i];

    auto* flags2 = const_cast<VkPipelineCreateFlags2CreateInfo*>(
        static_cast<const VkPipelineCreateFlags2CreateInfo*>(getPNextStructure(
            pCreateInfo->pNext, VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO)));
    if (flags2) {
      flags2->flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    } else {
      pCreateInfo->flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    }
  }
}

void ReplayCustomizationLayer::Pre(vkCreateComputePipelinesCommand& command) {
  for (uint32_t i = 0; i < command.m_createInfoCount.Value; ++i) {
    auto* pCreateInfo = &command.m_pCreateInfos.Value[i];

    auto* flags2 = const_cast<VkPipelineCreateFlags2CreateInfo*>(
        static_cast<const VkPipelineCreateFlags2CreateInfo*>(getPNextStructure(
            pCreateInfo->pNext, VK_STRUCTURE_TYPE_PIPELINE_CREATE_FLAGS_2_CREATE_INFO)));
    if (flags2) {
      flags2->flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    } else {
      pCreateInfo->flags &= ~VK_PIPELINE_CREATE_FAIL_ON_PIPELINE_COMPILE_REQUIRED_BIT;
    }
  }
}

void ReplayCustomizationLayer::Pre(vkAcquireNextImageKHRCommand& command) {
  m_Manager.GetSwapchainImageSyncService().HandleAcquireNextImage(command);
}

void ReplayCustomizationLayer::Pre(vkAcquireNextImage2KHRCommand& command) {
  m_Manager.GetSwapchainImageSyncService().HandleAcquireNextImage2(command);
}

// Per-fence pending-signal tracking is owned by FencePendingSignalService; the
// handlers below simply feed it the signalling/reset events.

// A fence created with VK_FENCE_CREATE_SIGNALED_BIT starts signalled, which is a
// consumable pending signal exactly like a submit/acquire.  The legacy state
// dynamic initializes fenceUsed = (flags & SIGNALED_BIT) in the CFenceState ctor
// (vulkanStateDynamic.h:1271), and that runs during replay too, so mirror it
// here.  Note the player replays vkCreateFence with the original create flags,
// so the live fence really is created signalled and a status poll will already
// observe VK_SUCCESS; this marking keeps the pending set a faithful mirror of
// legacy fenceUsed and guards the (filtered) vkWaitForFences subset selection.
void ReplayCustomizationLayer::Post(vkCreateFenceCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS && command.m_pCreateInfo.Value != nullptr &&
      (command.m_pCreateInfo.Value->flags & VK_FENCE_CREATE_SIGNALED_BIT)) {
    m_Manager.GetFencePendingSignalService().MarkPending(*command.m_pFence.Value);
  }
}

// A queue submit / sparse bind / acquire that carries a fence signals it, so the
// fence gains a pending signal (legacy vkQueueSubmit_SD etc. set fenceUsed=true).
void ReplayCustomizationLayer::Post(vkQueueSubmitCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Manager.GetFencePendingSignalService().MarkPending(command.m_fence.Value);
    ApplySubmittedCommandBufferEventStates(command.m_pSubmits.Value, command.m_submitCount.Value);
  }
  WaitAfterQueueSubmit(command.m_queue, command.m_Return.Value);
}

void ReplayCustomizationLayer::Post(vkQueueSubmit2Command& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Manager.GetFencePendingSignalService().MarkPending(command.m_fence.Value);
    ApplySubmittedCommandBufferEventStates(command.m_pSubmits.Value, command.m_submitCount.Value);
  }
  WaitAfterQueueSubmit(command.m_queue, command.m_Return.Value);
}

void ReplayCustomizationLayer::Post(vkQueueSubmit2KHRCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Manager.GetFencePendingSignalService().MarkPending(command.m_fence.Value);
    ApplySubmittedCommandBufferEventStates(command.m_pSubmits.Value, command.m_submitCount.Value);
  }
  WaitAfterQueueSubmit(command.m_queue, command.m_Return.Value);
}

void ReplayCustomizationLayer::Post(vkQueueBindSparseCommand& command) {
  if (command.m_Return.Value == VK_SUCCESS) {
    m_Manager.GetFencePendingSignalService().MarkPending(command.m_fence.Value);
  }
  // A sparse binding cannot signal the queue timeline, so later submits cannot wait for it.
  WaitAfterQueueSubmit(command.m_queue, command.m_Return.Value, false);
}

void ReplayCustomizationLayer::Post(vkAcquireNextImageKHRCommand& command) {
  // VK_SUBOPTIMAL_KHR still acquires (and signals); only a hard error does not.
  if (command.m_Return.Value == VK_SUCCESS || command.m_Return.Value == VK_SUBOPTIMAL_KHR) {
    m_Manager.GetFencePendingSignalService().MarkPending(command.m_fence.Value);
  }
}

void ReplayCustomizationLayer::Post(vkAcquireNextImage2KHRCommand& command) {
  if ((command.m_Return.Value == VK_SUCCESS || command.m_Return.Value == VK_SUBOPTIMAL_KHR) &&
      command.m_pAcquireInfo.Value != nullptr) {
    m_Manager.GetFencePendingSignalService().MarkPending(command.m_pAcquireInfo.Value->fence);
  }
}

// vkResetFences clears the pending signal for every fence in the array (legacy
// vkResetFences_SD sets fenceUsed=false for all fenceCount fences).
void ReplayCustomizationLayer::Post(vkResetFencesCommand& command) {
  if (command.m_Return.Value != VK_SUCCESS) {
    return;
  }
  for (uint32_t i = 0; i < command.m_pFences.Size; ++i) {
    m_Manager.GetFencePendingSignalService().ClearPending(command.m_pFences.Value[i]);
  }
}

// Drop tracking on destroy so a recycled VkFence handle does not inherit stale
// pending state.
void ReplayCustomizationLayer::Post(vkDestroyFenceCommand& command) {
  m_Manager.GetFencePendingSignalService().ClearPending(command.m_fence.Value);
}

void ReplayCustomizationLayer::WaitAfterQueueSubmit(HandleArgument<VkQueue>& queue,
                                                    VkResult submitResult,
                                                    [[maybe_unused]] bool tracksProgress) {
  const bool noRecordedWaits = false;
  if (!Configurator::Get().vulkan.player.waitAfterQueueSubmitWA && !noRecordedWaits) {
    return;
  }
  CALL_ONCE[noRecordedWaits] {
    if (noRecordedWaits) {
      LOG_INFO << "Stream records no CPU waits - waiting for the queue to go idle after every "
                  "submission.";
    } else {
      LOG_INFO << "Vulkan.Player.WaitAfterQueueSubmitWA is enabled - waiting for the queue to go "
                  "idle after every submission. Expect a large slowdown.";
    }
  };
  if ((submitResult != VK_SUCCESS) || !queue.Value) {
    return;
  }
  m_Manager.GetDeviceDispatchTable(queue.Value).vkQueueWaitIdle(queue.Value);
}

void ReplayCustomizationLayer::Pre(vkCmdBuildAccelerationStructuresKHRCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
    return;
  }
}

void ReplayCustomizationLayer::Pre(vkCmdBuildAccelerationStructuresIndirectKHRCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
    return;
  }
}

void ReplayCustomizationLayer::Pre(vkBuildAccelerationStructuresKHRCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
    return;
  }
  CALL_ONCE[] {
    LOG_ERROR << GetSkippedHostAddressMessage("vkBuildAccelerationStructuresKHR");
  };
  command.m_Skip = true;
}

// Copies read a source structure that was never built once builds are skipped
void ReplayCustomizationLayer::Pre(vkCmdCopyAccelerationStructureKHRCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
    return;
  }
}

// Micromaps only ever feed acceleration structure builds, so once those are skipped building one
// is dead work. The readers below are skipped for the same reason as the AS copy above - they
// would otherwise read a micromap that was never built.
void ReplayCustomizationLayer::Pre(vkCmdBuildMicromapsEXTCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
  }
}

void ReplayCustomizationLayer::Pre(vkBuildMicromapsEXTCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
    return;
  }
  CALL_ONCE[] {
    LOG_ERROR << GetSkippedHostAddressMessage("vkBuildMicromapsEXT");
  };
  command.m_Skip = true;
}

void ReplayCustomizationLayer::Pre(vkCmdCopyMicromapEXTCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
  }
}

void ReplayCustomizationLayer::Pre(vkCopyMicromapEXTCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
  }
}

void ReplayCustomizationLayer::Pre(vkCmdCopyMicromapToMemoryEXTCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
  }
}

void ReplayCustomizationLayer::Pre(vkCopyMicromapToMemoryEXTCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
    return;
  }
  if (command.m_pInfo.Value && command.m_pInfo.Value->dst.hostAddress) {
    CALL_ONCE[] {
      LOG_ERROR << GetSkippedHostAddressMessage("vkCopyMicromapToMemoryEXT");
    };
    command.m_Skip = true;
  }
}

void ReplayCustomizationLayer::Pre(vkCmdCopyMemoryToMicromapEXTCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
  }
}

void ReplayCustomizationLayer::Pre(vkCopyMemoryToMicromapEXTCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
    return;
  }
  if (command.m_pInfo.Value && command.m_pInfo.Value->src.hostAddress) {
    CALL_ONCE[] {
      LOG_ERROR << GetSkippedHostAddressMessage("vkCopyMemoryToMicromapEXT");
    };
    command.m_Skip = true;
  }
}

void ReplayCustomizationLayer::Pre(vkCopyAccelerationStructureToMemoryKHRCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
    return;
  }
  if (command.m_pInfo.Value && command.m_pInfo.Value->dst.hostAddress) {
    CALL_ONCE[] {
      LOG_ERROR << GetSkippedHostAddressMessage("vkCopyAccelerationStructureToMemoryKHR");
    };
    command.m_Skip = true;
  }
}

void ReplayCustomizationLayer::Pre(vkCopyMemoryToAccelerationStructureKHRCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
    return;
  }
  if (command.m_pInfo.Value && command.m_pInfo.Value->src.hostAddress) {
    CALL_ONCE[] {
      LOG_ERROR << GetSkippedHostAddressMessage("vkCopyMemoryToAccelerationStructureKHR");
    };
    command.m_Skip = true;
  }
}

void ReplayCustomizationLayer::Pre(vkCmdWriteMicromapsPropertiesEXTCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
  }
}

void ReplayCustomizationLayer::Pre(vkWriteMicromapsPropertiesEXTCommand& command) {
  if (SkipAccelerationStructureWork()) {
    command.m_Skip = true;
  }
}

// Skipping the conversion loses nothing when dstData is mapped memory: MapTrackingService
// write-watches every host-visible allocation, so the driver's write is recorded as a
// MappedDataMeta token and replays before the next submit could read it. A destination outside any
// tracked allocation is not restored at all, which the warning below cannot distinguish.
//
// A size query is dstData null alone - VUID-vkConvertCooperativeVectorMatrixNV-pInfo-10073 only
// forbids the reverse. It writes nothing but pDstSize, which the coder relocates into the decoded
// blob, so it is safe to run unless srcData is set, since nothing stops the driver reading it.
void ReplayCustomizationLayer::Pre(vkConvertCooperativeVectorMatrixNVCommand& command) {
  const auto* info = command.m_pInfo.Value;
  if (info == nullptr) {
    return;
  }
  if (info->dstData.hostAddress == nullptr) {
    // A non-null srcData is a capture-process address, and nothing in the spec stops the driver
    // reading it to size the result, so only a query with no pointer at all is safe to run.
    const bool driverMayReadStaleSource = info->srcData.hostAddress != nullptr;
    command.m_Skip = driverMayReadStaleSource;
    return; // a query converts nothing, so there is nothing to report either
  }

  command.m_Skip = true;
  CALL_ONCE[] {
    LOG_WARNING << "vkConvertCooperativeVectorMatrixNV: skipping the host-side matrix conversion. "
                   "Its srcData/dstData are capture-process host pointers that cannot be replayed. "
                   "The converted data is restored from the recorded mapped-memory update instead.";
  };
}

void ReplayCustomizationLayer::Pre(vkCreateRayTracingPipelinesKHRCommand& command) {
  if (SkipTraceRays()) {
    command.m_Skip = true;
    return;
  }

  m_RayTracingService.OnPreCreateRayTracingPipelines(command);
}

void ReplayCustomizationLayer::Post(vkCreateRayTracingPipelinesKHRCommand& command) {
  if (SkipTraceRays()) {
    return;
  }

  m_RayTracingService.OnPostCreateRayTracingPipelines(command);
}

void ReplayCustomizationLayer::Post(vkDestroyPipelineCommand& command) {
  if (SkipTraceRays()) {
    return;
  }

  m_RayTracingService.OnPostDestroyPipeline(command);
}

void ReplayCustomizationLayer::Pre(vkGetRayTracingShaderGroupHandlesKHRCommand& command) {
  if (SkipTraceRays()) {
    command.m_Skip = true;
    return;
  }

  m_RayTracingService.OnPreGetShaderGroupHandles(command);
}

void ReplayCustomizationLayer::Post(vkGetRayTracingShaderGroupHandlesKHRCommand& command) {
  if (SkipTraceRays()) {
    return;
  }

  m_RayTracingService.OnPostGetShaderGroupHandles(command);
}

void ReplayCustomizationLayer::Pre(vkCmdTraceRaysKHRCommand& command) {
  if (SkipTraceRays()) {
    command.m_Skip = true;
    return;
  }

  m_RayTracingService.OnPreTraceRays(command);
}

void ReplayCustomizationLayer::Post(vkCmdTraceRaysKHRCommand& command) {
  if (SkipTraceRays()) {
    return;
  }

  m_RayTracingService.OnPostTraceRays(command);
}

void ReplayCustomizationLayer::Pre(vkCmdTraceRaysIndirectKHRCommand& command) {
  if (SkipTraceRays()) {
    command.m_Skip = true;
    return;
  }

  m_RayTracingService.OnPreTraceRaysIndirect(command);
}

void ReplayCustomizationLayer::Post(vkCmdTraceRaysIndirectKHRCommand& command) {
  if (SkipTraceRays()) {
    return;
  }

  m_RayTracingService.OnPostTraceRaysIndirect(command);
}

void ReplayCustomizationLayer::Pre(vkCmdTraceRaysIndirect2KHRCommand& command) {
  if (SkipTraceRays()) {
    command.m_Skip = true;
    return;
  }
}

} // namespace vulkan
} // namespace gits
