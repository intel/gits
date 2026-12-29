// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "captureCustomizationLayer.h"
#include "argumentCoders.h"
#include "captureManager.h"
#include "commandSerializersCustom.h"
#include "configurator.h"
#include "externalHandleService.h"
#include "handleMapService.h"
#include "log.h"
#include "vulkanHelpers.h"

#include <algorithm>
#include <cstring>
#include <string>
#include <vector>

namespace gits {
namespace vulkan {

thread_local VkMemoryAllocateInfo CaptureCustomizationLayer::s_AllocateInfo;
thread_local CaptureCustomizationLayer::BufferCreateInfoCopy
    CaptureCustomizationLayer::s_CreateBufferInfo;
thread_local VkDeviceBufferMemoryRequirements
    CaptureCustomizationLayer::s_BufferMemoryRequirementsInfo;
thread_local CaptureCustomizationLayer::BufferCreateInfoCopy
    CaptureCustomizationLayer::s_BufferCreateInfo;
thread_local VkDeviceImageMemoryRequirements
    CaptureCustomizationLayer::s_ImageMemoryRequirementsInfo;
thread_local VkImageCreateInfo CaptureCustomizationLayer::s_ImageCreateInfo;

thread_local VkImageCreateInfo CaptureCustomizationLayer::s_ImageCreateCommandInfo;

void CaptureCustomizationLayer::CopyBufferCreateInfo(const VkBufferCreateInfo& createInfo,
                                                     BufferCreateInfoCopy& copy) {
  copy.CreateInfo = createInfo;
  copy.CreateInfo.pNext =
      copy.PNext.Copy(createInfo.pNext, VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO);
}

void CaptureCustomizationLayer::ModifyImageCreateInfo(VkImageCreateInfo& createInfo) {
  if (!isBitSet(createInfo.usage, VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT)) {
    createInfo.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
  }
}

// Requirements queried from a create info instead of a handle bypass the modifications GITS applies
// on resource creation, so the application would size its allocations for a resource it never gets
void CaptureCustomizationLayer::PatchMemoryRequirementsInfo(
    PointerArgument<VkDeviceBufferMemoryRequirements>& pInfo) {
  if (!pInfo.Value || !pInfo.Value->pCreateInfo) {
    return;
  }

  CopyBufferCreateInfo(*pInfo.Value->pCreateInfo, s_BufferCreateInfo);
  AddBufferUsage(s_BufferCreateInfo.CreateInfo, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);

  s_BufferMemoryRequirementsInfo = *pInfo.Value;
  s_BufferMemoryRequirementsInfo.pCreateInfo = &s_BufferCreateInfo.CreateInfo;
  pInfo.Value = &s_BufferMemoryRequirementsInfo;
}

void CaptureCustomizationLayer::PatchMemoryRequirementsInfo(
    PointerArgument<VkDeviceImageMemoryRequirements>& pInfo) {
  if (!pInfo.Value || !pInfo.Value->pCreateInfo) {
    return;
  }

  s_ImageCreateInfo = *pInfo.Value->pCreateInfo;
  ModifyImageCreateInfo(s_ImageCreateInfo);

  s_ImageMemoryRequirementsInfo = *pInfo.Value;
  s_ImageMemoryRequirementsInfo.pCreateInfo = &s_ImageCreateInfo;
  pInfo.Value = &s_ImageMemoryRequirementsInfo;
}

void CaptureCustomizationLayer::Pre(vkCreateBufferCommand& command) {
  if (!command.m_pCreateInfo.Value) {
    return;
  }

  CopyBufferCreateInfo(*command.m_pCreateInfo.Value, s_CreateBufferInfo);
  AddBufferUsage(s_CreateBufferInfo.CreateInfo, VK_BUFFER_USAGE_TRANSFER_SRC_BIT);
  command.m_pCreateInfo.Value = &s_CreateBufferInfo.CreateInfo;
}

void CaptureCustomizationLayer::Pre(vkGetDeviceBufferMemoryRequirementsCommand& command) {
  PatchMemoryRequirementsInfo(command.m_pInfo);
}

void CaptureCustomizationLayer::Pre(vkGetDeviceBufferMemoryRequirementsKHRCommand& command) {
  PatchMemoryRequirementsInfo(command.m_pInfo);
}

void CaptureCustomizationLayer::Pre(vkGetDeviceImageMemoryRequirementsCommand& command) {
  PatchMemoryRequirementsInfo(command.m_pInfo);
}

void CaptureCustomizationLayer::Pre(vkGetDeviceImageMemoryRequirementsKHRCommand& command) {
  PatchMemoryRequirementsInfo(command.m_pInfo);
}

void CaptureCustomizationLayer::Pre(vkGetDeviceImageSparseMemoryRequirementsCommand& command) {
  PatchMemoryRequirementsInfo(command.m_pInfo);
}

void CaptureCustomizationLayer::Pre(vkGetDeviceImageSparseMemoryRequirementsKHRCommand& command) {
  PatchMemoryRequirementsInfo(command.m_pInfo);
}

void CaptureCustomizationLayer::Pre(vkCreateImageCommand& command) {
  if (!command.m_pCreateInfo.Value || !command.m_pImage.Value) {
    return;
  }

  s_ImageCreateCommandInfo = *command.m_pCreateInfo.Value;
  command.m_pCreateInfo.Value = &s_ImageCreateCommandInfo;
  ModifyImageCreateInfo(s_ImageCreateCommandInfo);
}

#ifdef VK_USE_PLATFORM_WIN32_KHR
namespace {
thread_local GITSKey tl_importedHandleMetaKey{};

HANDLE ImportedMemoryHandle(const VkMemoryAllocateInfo* allocateInfo) {
  if (!allocateInfo) {
    return nullptr;
  }
  const auto* info = static_cast<const VkImportMemoryWin32HandleInfoKHR*>(getPNextStructure(
      allocateInfo->pNext, VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR));
  return info ? info->handle : nullptr;
}
} // namespace
#endif // VK_USE_PLATFORM_WIN32_KHR

void CaptureCustomizationLayer::Pre(vkAllocateMemoryCommand& command) {
#ifdef VK_USE_PLATFORM_WIN32_KHR
  ReserveImportedHandleMeta(ImportedMemoryHandle(command.m_pAllocateInfo.Value));
#endif
  if (!command.m_pAllocateInfo.Value || !command.m_pMemory.Value) {
    return;
  }

  s_AllocateInfo = *command.m_pAllocateInfo.Value;
  command.m_pAllocateInfo.Value = &s_AllocateInfo;
}

void CaptureCustomizationLayer::Post(vkAllocateMemoryCommand& command) {
#ifdef VK_USE_PLATFORM_WIN32_KHR
  RecordImportedHandleMeta(command.m_ThreadId, ImportedMemoryHandle(command.m_pAllocateInfo.Value),
                           "vkAllocateMemory", command.m_Key);
#endif
}

void CaptureCustomizationLayer::Post(vkFreeMemoryCommand& command) {
  stream::ExternalHandleService::Get().RemoveRecordedExports(
      stream::MakeObjectId(stream::VulkanObjectKind::DeviceMemory, command.m_memory.Key));
}

void CaptureCustomizationLayer::Post(vkDestroySemaphoreCommand& command) {
  stream::ExternalHandleService::Get().RemoveRecordedExports(
      stream::MakeObjectId(stream::VulkanObjectKind::Semaphore, command.m_semaphore.Key));
}

#ifdef VK_USE_PLATFORM_WIN32_KHR
void CaptureCustomizationLayer::Post(vkGetMemoryWin32HandleKHRCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pHandle.Value ||
      !command.m_pGetWin32HandleInfo.Value || command.m_pGetWin32HandleInfo.HandleKeys.empty()) {
    return;
  }
  const auto owner = stream::MakeObjectId(stream::VulkanObjectKind::DeviceMemory,
                                          command.m_pGetWin32HandleInfo.HandleKeys[0]);
  stream::ExternalHandleService::Get().AddRecordedExport(
      owner, command.m_Key, *command.m_pHandle.Value,
      IsNtHandleType(command.m_pGetWin32HandleInfo.Value->handleType));
}

void CaptureCustomizationLayer::Post(vkGetSemaphoreWin32HandleKHRCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pHandle.Value ||
      !command.m_pGetWin32HandleInfo.Value || command.m_pGetWin32HandleInfo.HandleKeys.empty()) {
    return;
  }
  const auto owner = stream::MakeObjectId(stream::VulkanObjectKind::Semaphore,
                                          command.m_pGetWin32HandleInfo.HandleKeys[0]);
  stream::ExternalHandleService::Get().AddRecordedExport(
      owner, command.m_Key, *command.m_pHandle.Value,
      IsNtHandleType(command.m_pGetWin32HandleInfo.Value->handleType));
}

// The meta command precedes the import, so its key is taken before the import takes its own. A
// handle that no recorded command exported comes from outside the stream and is recorded as
// before; so is an import by name.
void CaptureCustomizationLayer::ReserveImportedHandleMeta(HANDLE handle) {
  tl_importedHandleMetaKey = 0;
  if (handle && stream::ExternalHandleService::Get().HasRecordedExport(handle)) {
    tl_importedHandleMetaKey = m_Manager.CreateCommandKey();
  }
}

void CaptureCustomizationLayer::RecordImportedHandleMeta(uint32_t threadId,
                                                         HANDLE handle,
                                                         const char* command,
                                                         uint64_t commandKey) {
  if (tl_importedHandleMetaKey == 0) {
    return;
  }
  ImportedHandleMetaCommand meta(threadId);
  meta.m_Key = tl_importedHandleMetaKey;
  tl_importedHandleMetaKey = 0;
  meta.m_ExportKey.Value =
      stream::ExternalHandleService::Get().GetRecordedExportKey(handle, meta.m_Key);
  if (meta.m_ExportKey.Value == 0) {
    m_Recorder.Skip(meta.m_Key);
    GITS_ASSERT(false, std::string(command) + " (key " + std::to_string(commandKey) +
                           ") imports a handle that another recorded command exported, but no "
                           "export of it precedes the import, so the stream cannot replay it.");
  }
  m_Recorder.Record(meta.m_Key, new ImportedHandleMetaSerializer(meta));
}

void CaptureCustomizationLayer::Pre(vkImportSemaphoreWin32HandleKHRCommand& command) {
  const VkImportSemaphoreWin32HandleInfoKHR* info = command.m_pImportSemaphoreWin32HandleInfo.Value;
  ReserveImportedHandleMeta(info ? info->handle : nullptr);
}

void CaptureCustomizationLayer::Post(vkImportSemaphoreWin32HandleKHRCommand& command) {
  const VkImportSemaphoreWin32HandleInfoKHR* info = command.m_pImportSemaphoreWin32HandleInfo.Value;
  RecordImportedHandleMeta(command.m_ThreadId, info ? info->handle : nullptr,
                           "vkImportSemaphoreWin32HandleKHR", command.m_Key);
}
#endif // VK_USE_PLATFORM_WIN32_KHR

} // namespace vulkan
} // namespace gits
