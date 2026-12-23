// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once
#include "arguments.h"

#include "objectState.h"

#include <vector>
#include <map>
#include <unordered_map>
#include <set>
#include <limits>

namespace gits {
namespace DirectX {

class StateTrackingService;
class ResourceStateTrackingService;

class ResourceContentRestore {
public:
  ResourceContentRestore(StateTrackingService& stateService) : m_StateService(stateService) {}
  void AddCommittedResourceState(ResourceState* resourceState);
  void AddPlacedResourceState(ResourceState* resourceState);
  void RestoreContent(const std::vector<ObjectKey>& resourceKeys, bool backBuffer = false);
  void CleanupRestoreUnmappableResources();
  void RestoreBackBuffer(ID3D12CommandQueue* commandQueue,
                         ObjectKey commandQueueKey,
                         ObjectKey resourceKey,
                         ID3D12Resource* resource);

private:
  struct ResourceInfo {
    ID3D12Resource* Resource{};
    ObjectKey Key{};
    ObjectKey HeapKey{};
  };

private:
  void RestoreMappableResources(const std::vector<ResourceInfo>& resourceInfos);
  unsigned RestoreUnmappableResources(std::vector<ResourceInfo>& unmappableResourceStates,
                                      unsigned resourceStartIndex,
                                      UINT64 maxBatchSize);
  void GetSubresourceSizes(
      ID3D12Device* device,
      D3D12_RESOURCE_DESC& desc,
      std::vector<std::pair<UINT64, D3D12_PLACED_SUBRESOURCE_FOOTPRINT>>& sizes);
  void InitRestoreUnmappableResources(bool backBuffer);
  UINT64 GetAlignedSize(UINT64 size);
  bool IsBarrierRestricted(ObjectKey resourceKey);
  bool IsSamplerFeedback(ResourceState* resourceState);
  ID3D12Resource* CreateAuxiliaryPlacedResource(ObjectKey primaryResourceKey);
  ObjectKey CreateSubcaptureAuxiliaryPlacedResource(ObjectKey primaryResourceKey);
  void EvictPrevResidencyObjects();
  void CopySourceBarrier(ResourceInfo& state, bool RestoreState);

private:
  static constexpr size_t m_TexturesMaxBatchSize{0x1000};
  static constexpr size_t m_BuffersMaxBatchSize{0x100000};
  // Content is recorded in a single command and encoded command size is 32-bit.
  // Leaves room for the remaining command arguments.
  static constexpr UINT64 m_ContentMaxSize{std::numeric_limits<unsigned>::max() - 0x1000};

  StateTrackingService& m_StateService;
  std::unordered_map<ObjectKey, ResourceInfo> m_MappableResourceStates;
  std::unordered_map<ObjectKey, ResourceInfo> m_UnmappableResourceBuffers;
  std::unordered_map<ObjectKey, ResourceInfo> m_UnmappableResourceTextures;

  ID3D12Device* m_Device{};
  ID3D12CommandQueue* m_CommandQueue{};
  ID3D12CommandAllocator* m_CommandAllocator{};
  ID3D12GraphicsCommandList* m_CommandList{};
  ID3D12Fence* m_Fence{};
  UINT64 m_CurrentFenceValue{};
  ObjectKey m_CommandQueueKey{};
  ObjectKey m_CommandAllocatorKey{};
  ObjectKey m_CommandListKey{};
  ObjectKey m_FenceKey{};
  ObjectKey m_UploadResourceKey{};
  UINT64 m_RecordedFenceValue{};
  size_t m_UploadResourceSize{};
  bool m_RestoreUnmappableResourcesInitialized{};
  std::set<ObjectKey> m_PrevResidencyKeys;
  std::set<ID3D12Pageable*> m_PrevResidencyObjects;
};

} // namespace DirectX
} // namespace gits
