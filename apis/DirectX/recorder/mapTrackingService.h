// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once
#include "arguments.h"

#include "orderingRecorder.h"

#include <mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <memory>
#include <d3d12.h>

namespace gits {
namespace DirectX {

class MapTrackingService {
public:
  MapTrackingService(stream::OrderingRecorder* recorder);

  void EnableWriteWatch(D3D12_HEAP_PROPERTIES& properties, D3D12_HEAP_FLAGS& flags);
  void StoreAppHeapProperties(ObjectKey key,
                              const D3D12_HEAP_PROPERTIES& properties,
                              D3D12_HEAP_FLAGS flags);
  void StoreShadowMemoryHeap(ObjectKey key);
  void StorePlacedResourceHeap(ObjectKey resourceKey, ObjectKey heapKey);
  void RestoreAppHeapProperties(ObjectKey key,
                                D3D12_HEAP_PROPERTIES* properties,
                                D3D12_HEAP_FLAGS* flags);
  void MapResource(ObjectKey resourceKey,
                   ID3D12Resource* resource,
                   unsigned subresourceIndex,
                   void** mappedData);
  void UnmapResource(ObjectKey resourceKey, unsigned subresourceIndex);
  void ExecuteCommandLists();
  void DestroyResource(ObjectKey resourceKey);

private:
  bool m_ShadowMemory{false};
  struct MappedInfo {
    MappedInfo() = default;
    ~MappedInfo() {
      if (ShadowAddress) {
        VirtualFree(ShadowAddress, 0, MEM_RELEASE);
      }
    }
    MappedInfo(const MappedInfo&) = delete;
    MappedInfo& operator=(const MappedInfo&) = delete;

    ObjectKey ResourceKey{};
    char* MappedAddress{};
    char* ShadowAddress{};
    size_t Size{};
    int MapCount{};
    std::vector<void*> WatchedPages;
  };
  std::unordered_map<ObjectKey, std::map<unsigned, std::unique_ptr<MappedInfo>>> m_MappedData;

  struct AppHeapProperties {
    D3D12_HEAP_PROPERTIES Properties{};
    D3D12_HEAP_FLAGS Flags{};
  };
  std::unordered_map<ObjectKey, AppHeapProperties> m_AppHeapProperties;
  std::unordered_set<ObjectKey> m_ShadowMemoryHeaps;

  size_t m_PageSize{0};
  std::mutex m_Mutex;

  stream::OrderingRecorder* m_Recorder{};

private:
  bool IsUploadHeap(D3D12_HEAP_TYPE heapType, D3D12_CPU_PAGE_PROPERTY cpuPageProperty);
  bool UsesWriteWatchHeap(const D3D12_HEAP_PROPERTIES& properties);
  void CaptureModifiedData(MappedInfo* info);
  void CaptureData(
      ObjectKey resourceKey, void* mappedAddress, unsigned offset, void* data, unsigned dataSize);
  size_t GetSubresourceSize(ID3D12Resource* resource, unsigned subresource);
};

} // namespace DirectX
} // namespace gits
