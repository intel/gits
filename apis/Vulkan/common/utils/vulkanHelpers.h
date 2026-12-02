// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "log.h"
#include "vulkanHeader2.h"

#include <algorithm>
#include <bit>
#include <iterator>
#include <limits>
#include <vector>

namespace gits {
namespace vulkan {

inline const void* getPNextStructure(const void* pNext, VkStructureType structureType) {
  const VkBaseInStructure* pNextPtr = (const VkBaseInStructure*)pNext;
  while (pNextPtr != nullptr) {
    if (pNextPtr->sType == structureType) {
      return pNextPtr;
    }
    pNextPtr = (const VkBaseInStructure*)pNextPtr->pNext;
  }
  return nullptr;
}

// Returns true if the pNext chain of a VkMemoryAllocateInfo imports the memory.
inline bool IsMemoryImport(const void* pNext) {
  static const VkStructureType importTypes[] = {
      VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_NV,
      VK_STRUCTURE_TYPE_IMPORT_MEMORY_WIN32_HANDLE_INFO_KHR,
      VK_STRUCTURE_TYPE_IMPORT_MEMORY_FD_INFO_KHR,
      VK_STRUCTURE_TYPE_IMPORT_ANDROID_HARDWARE_BUFFER_INFO_ANDROID,
      VK_STRUCTURE_TYPE_IMPORT_MEMORY_HOST_POINTER_INFO_EXT,
      VK_STRUCTURE_TYPE_IMPORT_METAL_BUFFER_INFO_EXT,
      VK_STRUCTURE_TYPE_IMPORT_MEMORY_ZIRCON_HANDLE_INFO_FUCHSIA,
      VK_STRUCTURE_TYPE_IMPORT_MEMORY_BUFFER_COLLECTION_FUCHSIA,
      VK_STRUCTURE_TYPE_IMPORT_NATIVE_BUFFER_INFO_OHOS,
      VK_STRUCTURE_TYPE_IMPORT_SCREEN_BUFFER_INFO_QNX,
      VK_STRUCTURE_TYPE_IMPORT_MEMORY_METAL_HANDLE_INFO_EXT,
  };
  return std::any_of(std::begin(importTypes), std::end(importTypes), [pNext](VkStructureType type) {
    return getPNextStructure(pNext, type) != nullptr;
  });
}

// A chained VkBufferUsageFlags2CreateInfo replaces VkBufferCreateInfo::usage.
inline VkBufferUsageFlags2 GetBufferUsage(const VkBufferCreateInfo& createInfo) {
  auto* usage2 = static_cast<const VkBufferUsageFlags2CreateInfo*>(
      getPNextStructure(createInfo.pNext, VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO));
  return usage2 ? usage2->usage : createInfo.usage;
}

// The pNext chain up to the VkBufferUsageFlags2CreateInfo must be owned by the caller.
inline void AddBufferUsage(VkBufferCreateInfo& createInfo, VkBufferUsageFlags2 usage) {
  auto* usage2 =
      const_cast<VkBufferUsageFlags2CreateInfo*>(static_cast<const VkBufferUsageFlags2CreateInfo*>(
          getPNextStructure(createInfo.pNext, VK_STRUCTURE_TYPE_BUFFER_USAGE_FLAGS_2_CREATE_INFO)));
  if (usage2) {
    usage2->usage |= usage;
    return;
  }

  constexpr VkBufferUsageFlags2 legacyMask = std::numeric_limits<VkBufferUsageFlags>::max();
  GITS_ASSERT((usage & ~legacyMask) == 0,
              "Cannot add 64-bit buffer usage without VkBufferUsageFlags2CreateInfo.");
  createInfo.usage |= static_cast<VkBufferUsageFlags>(usage);
}

// Returns the number of physical devices of a logical device created with the given info.
inline uint32_t GetDeviceGroupSize(const VkDeviceCreateInfo& createInfo) {
  const auto* groupInfo = static_cast<const VkDeviceGroupDeviceCreateInfo*>(
      getPNextStructure(createInfo.pNext, VK_STRUCTURE_TYPE_DEVICE_GROUP_DEVICE_CREATE_INFO));
  return groupInfo && groupInfo->physicalDeviceCount > 1 ? groupInfo->physicalDeviceCount : 1;
}

// Returns true if memory allocated with the given info has multiple instances, which cannot be
// mapped. Without an explicit device mask, the memory has an instance on every physical device of
// the logical device.
inline bool HasMultipleInstances(const VkMemoryAllocateInfo& allocateInfo,
                                 const VkPhysicalDeviceMemoryProperties& memoryProperties,
                                 uint32_t deviceGroupSize) {
  const VkMemoryType& memoryType = memoryProperties.memoryTypes[allocateInfo.memoryTypeIndex];
  if (!(memoryProperties.memoryHeaps[memoryType.heapIndex].flags &
        VK_MEMORY_HEAP_MULTI_INSTANCE_BIT)) {
    return false;
  }
  const auto* flagsInfo = static_cast<const VkMemoryAllocateFlagsInfo*>(
      getPNextStructure(allocateInfo.pNext, VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO));
  if (flagsInfo && (flagsInfo->flags & VK_MEMORY_ALLOCATE_DEVICE_MASK_BIT)) {
    return std::popcount(flagsInfo->deviceMask) > 1;
  }
  return deviceGroupSize > 1;
}

#ifdef VK_USE_PLATFORM_WIN32_KHR
// A byte range of a mapping, relative to the mapping start.
struct MappedRange {
  uint64_t Offset;
  uint64_t Size;
};

// Committed ranges of a mapping that can be read, or written if write is set. An externally owned
// heap can be mapped in allocation sized slots with only the pages of the resource bound to it
// committed, so the tail of such a mapping stays reserved for as long as it is mapped.
inline std::vector<MappedRange> AccessibleRanges(const void* base, uint64_t size, bool write) {
  constexpr DWORD writable =
      PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
  constexpr DWORD readable = writable | PAGE_READONLY | PAGE_EXECUTE_READ;
  std::vector<MappedRange> ranges;
  const auto* start = static_cast<const char*>(base);
  uint64_t offset = 0;
  while (offset < size) {
    MEMORY_BASIC_INFORMATION info{};
    if (VirtualQuery(start + offset, &info, sizeof(info)) == 0) {
      break;
    }
    const auto* regionEnd = static_cast<const char*>(info.BaseAddress) + info.RegionSize;
    const uint64_t chunk =
        (std::min)(size - offset, static_cast<uint64_t>(regionEnd - (start + offset)));
    const bool accessible = info.State == MEM_COMMIT && !(info.Protect & PAGE_GUARD) &&
                            (info.Protect & (write ? writable : readable));
    if (accessible) {
      if (!ranges.empty() && ranges.back().Offset + ranges.back().Size == offset) {
        ranges.back().Size += chunk;
      } else {
        ranges.push_back({offset, chunk});
      }
    }
    offset += chunk;
  }
  return ranges;
}
#endif // VK_USE_PLATFORM_WIN32_KHR

inline bool isBitSet(VkFlags64 flags, VkFlags64 bit) {
  return (flags & bit) == bit;
}

inline bool IsMemoryExport(const void* pNext) {
  return getPNextStructure(pNext, VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO) != nullptr ||
         getPNextStructure(pNext, VK_STRUCTURE_TYPE_EXPORT_MEMORY_ALLOCATE_INFO_NV) != nullptr;
}

// KMT handles are global names rather than NT handles owned by the process.
inline bool IsNtHandleType(VkExternalMemoryHandleTypeFlagBits type) {
  return type != VK_EXTERNAL_MEMORY_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT &&
         type != VK_EXTERNAL_MEMORY_HANDLE_TYPE_D3D11_TEXTURE_KMT_BIT;
}

inline bool IsNtHandleType(VkExternalSemaphoreHandleTypeFlagBits type) {
  return type != VK_EXTERNAL_SEMAPHORE_HANDLE_TYPE_OPAQUE_WIN32_KMT_BIT;
}

inline bool IsImageDescriptorType(const VkWriteDescriptorSet& s) {
  auto type = s.descriptorType;
  return (type == VK_DESCRIPTOR_TYPE_SAMPLER || type == VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER ||
          type == VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE || type == VK_DESCRIPTOR_TYPE_STORAGE_IMAGE ||
          type == VK_DESCRIPTOR_TYPE_INPUT_ATTACHMENT) &&
         s.pImageInfo;
}

inline bool IsBufferDescriptorType(const VkWriteDescriptorSet& s) {
  auto type = s.descriptorType;
  return (type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER || type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER ||
          type == VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC ||
          type == VK_DESCRIPTOR_TYPE_STORAGE_BUFFER_DYNAMIC) &&
         s.pBufferInfo;
}

inline bool IsTexelBufferDescriptorType(const VkWriteDescriptorSet& s) {
  auto type = s.descriptorType;
  return (type == VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER ||
          type == VK_DESCRIPTOR_TYPE_STORAGE_TEXEL_BUFFER) &&
         s.pTexelBufferView;
}

inline bool IsAccelerationStructureDescriptorType(const VkWriteDescriptorSet& s) {
  auto type = s.descriptorType;
  auto* pASWrite = (VkWriteDescriptorSetAccelerationStructureKHR*)getPNextStructure(
      s.pNext, VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET_ACCELERATION_STRUCTURE_KHR);
  return (type == VK_DESCRIPTOR_TYPE_ACCELERATION_STRUCTURE_KHR) && pASWrite;
}

} // namespace vulkan
} // namespace gits
