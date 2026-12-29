// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "orderingRecorder.h"
#include "pNextChainCopy.h"
#include "vulkanHeader2.h"
#include <functional>
#include <utility>
#include <vector>

namespace gits {
namespace vulkan {

class CaptureManager;

class CaptureCustomizationLayer : public Layer {
public:
  CaptureCustomizationLayer(CaptureManager& manager,
                            stream::OrderingRecorder& recorder,
                            std::function<void()> observeCompletion = {})
      : Layer("CaptureCustomization"), m_Manager(manager), m_Recorder(recorder) {}

  void Pre(vkCreateBufferCommand& command) override;
  void Pre(vkCreateImageCommand& command) override;

  void Pre(vkGetDeviceBufferMemoryRequirementsCommand& command) override;
  void Pre(vkGetDeviceBufferMemoryRequirementsKHRCommand& command) override;
  void Pre(vkGetDeviceImageMemoryRequirementsCommand& command) override;
  void Pre(vkGetDeviceImageMemoryRequirementsKHRCommand& command) override;
  void Pre(vkGetDeviceImageSparseMemoryRequirementsCommand& command) override;
  void Pre(vkGetDeviceImageSparseMemoryRequirementsKHRCommand& command) override;

  // Also records an ImportedHandleMetaCommand before an import of memory by a Win32 handle (see
  // vkImportSemaphoreWin32HandleKHR).
  void Pre(vkAllocateMemoryCommand& command) override;
  void Post(vkAllocateMemoryCommand& command) override;
  void Post(vkFreeMemoryCommand& command) override;
  void Post(vkDestroySemaphoreCommand& command) override;
#ifdef VK_USE_PLATFORM_WIN32_KHR
  // Stores exported handles for the recorders of other APIs. See ExternalHandleService.
  void Post(vkGetMemoryWin32HandleKHRCommand& command) override;
  void Post(vkGetSemaphoreWin32HandleKHRCommand& command) override;
  // Records an ImportedHandleMetaCommand before the import of a handle another recorded command
  // exported. The import itself is recorded as it is.
  void Pre(vkImportSemaphoreWin32HandleKHRCommand& command) override;
  void Post(vkImportSemaphoreWin32HandleKHRCommand& command) override;
#endif

private:
#ifdef VK_USE_PLATFORM_WIN32_KHR
  // Takes the key of the ImportedHandleMetaCommand of an import of `handle` before the import
  // takes its own, if another recorded command exported the handle, and records that command
  // after the import `command` with the key `commandKey`.
  void ReserveImportedHandleMeta(HANDLE handle);
  void RecordImportedHandleMeta(uint32_t threadId,
                                HANDLE handle,
                                const char* command,
                                uint64_t commandKey);
#endif

  void ModifyImageCreateInfo(VkImageCreateInfo& createInfo);
  // The queried create info has to match the one GITS creates the resource with
  void PatchMemoryRequirementsInfo(PointerArgument<VkDeviceBufferMemoryRequirements>& pInfo);
  void PatchMemoryRequirementsInfo(PointerArgument<VkDeviceImageMemoryRequirements>& pInfo);

  // A copy of a buffer create info, with its pNext chain copied up to the
  // VkBufferUsageFlags2CreateInfo, so the usage can be extended without writing to application
  // memory. The rest of the chain is the application's. A structure unknown to GITS before the
  // usage cannot be copied, which fails the recording.
  struct BufferCreateInfoCopy {
    VkBufferCreateInfo CreateInfo{};
    PNextChainCopy PNext;
  };

  static void CopyBufferCreateInfo(const VkBufferCreateInfo& createInfo,
                                   BufferCreateInfoCopy& copy);

  static thread_local VkMemoryAllocateInfo s_AllocateInfo;
  static thread_local BufferCreateInfoCopy s_CreateBufferInfo;
  static thread_local VkDeviceBufferMemoryRequirements s_BufferMemoryRequirementsInfo;
  static thread_local BufferCreateInfoCopy s_BufferCreateInfo;
  static thread_local VkDeviceImageMemoryRequirements s_ImageMemoryRequirementsInfo;
  static thread_local VkImageCreateInfo s_ImageCreateInfo;

  static thread_local VkImageCreateInfo s_ImageCreateCommandInfo;

  CaptureManager& m_Manager;
  stream::OrderingRecorder& m_Recorder;
}; // class CaptureCustomizationLayer

} // namespace vulkan
} // namespace gits
