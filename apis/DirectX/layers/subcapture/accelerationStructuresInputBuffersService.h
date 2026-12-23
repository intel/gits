// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once
#include "arguments.h"

#include "commandsAuto.h"
#include "reservedResourcesService.h"
#include "objectState.h"
#include "resourceStateTracker.h"
#include "capturePlayerGpuAddressService.h"
#include "subcaptureRecorder.h"
#include "hashUtils.h"
#include "resourceDump.h"

#include <cstdint>
#include <unordered_map>
#include <mutex>
#include <vector>

namespace gits {
namespace DirectX {

class StateTrackingService;

class AccelerationStructuresInputBuffersService {
public:
  AccelerationStructuresInputBuffersService(StateTrackingService& stateService,
                                            ReservedResourcesService& reservedResourcesService,
                                            ResourceStateTracker& resourceStateTracker,
                                            CapturePlayerGpuAddressService& gpuAddressService,
                                            SubcaptureRecorder& recorder)
      : m_StateService(stateService),
        m_ReservedResourcesService(reservedResourcesService),
        m_ResourceStateTracker(resourceStateTracker),
        m_GpuAddressService(gpuAddressService),
        m_Recorder(recorder) {}

  void ExecuteCommandLists(ID3D12CommandQueueExecuteCommandListsCommand& c);
  void CommandQueueWait(ID3D12CommandQueueWaitCommand& c);
  void CommandQueueSignal(ID3D12CommandQueueSignalCommand& c);
  void FenceSignal(CommandKey key, ObjectKey fenceKey, UINT64 fenceValue);
  void DirectStorageQueueWait(CommandKey key,
                              ObjectKey queueKey,
                              ObjectKey fenceKey,
                              UINT64 fenceValue);
  void DirectStorageQueueSignal(CommandKey key,
                                ObjectKey queueKey,
                                ObjectKey fenceKey,
                                UINT64 fenceValue);
  void DirectStorageQueueSubmit(ObjectKey queueKey);

  void StoreBufferRegion(ObjectKey bufferKey, unsigned bufferOffset, unsigned bufferSize);
  void StoreBuffers(CommandKey commandKey, ID3D12GraphicsCommandList* commandList);

  void RestoreBuffersInitialization(std::vector<CommandKey>& commandKeys, ObjectKey deviceKey);
  void RestoreBuffers(CommandKey commandKey, ObjectKey commandListBarriersKey);
  void RestoreBuffersCleanup();

private:
  StateTrackingService& m_StateService;
  ReservedResourcesService& m_ReservedResourcesService;
  ResourceStateTracker& m_ResourceStateTracker;
  CapturePlayerGpuAddressService& m_GpuAddressService;
  SubcaptureRecorder& m_Recorder;

  struct BufferRegion {
    unsigned Start{};
    unsigned End{};
  };
  std::unordered_map<ObjectKey, std::vector<BufferRegion>> m_BufferRegionsByInputKey;

  struct InputBuffers {
    std::unordered_map<ObjectKey, ResourceState*> Buffers;
    std::unordered_map<ObjectKey, ReservedResourcesService::TiledResource> TiledResources;
  };
  std::unordered_map<CommandKey, std::unique_ptr<InputBuffers>> m_InputBuffers;

  struct RestoredBufferRegion {
    uint64_t Start{};
    uint64_t End{};
    unsigned Hash{};
  };
  std::unordered_map<ObjectKey, std::vector<RestoredBufferRegion>> m_RestoredBufferRegions;
  std::unordered_map<ObjectKey, std::unordered_set<unsigned>> m_TiledResourceUpdatesRestored;
  std::unordered_map<ObjectKey, std::vector<ReservedResourcesService::Tile>>
      m_TiledResourceTilesRestored;

  ObjectKey m_CommandQueueKey{};
  ObjectKey m_CommandAllocatorKey{};
  ObjectKey m_CommandListKey{};
  ObjectKey m_FenceKey{};
  ObjectKey m_UploadBufferKey{};
  UINT64 m_RecordedFenceValue{};
  size_t m_UploadBufferSize{};

private:
  class BufferInputDump : public ResourceDump {
  public:
    void DumpBuffer(ID3D12GraphicsCommandList* commandList,
                    ID3D12Resource* resource,
                    ObjectKey resourceKey,
                    unsigned offset,
                    unsigned size,
                    BarrierState resourceState,
                    CommandKey buildCallKey,
                    bool isMappable);

  public:
    struct InputBuffer {
      ObjectKey BufferKey{};
      unsigned Offset{};
      unsigned BufferHash{};
      bool IsMappable{};
      std::unique_ptr<std::vector<char>> BufferData;
    };
    std::vector<InputBuffer>& GetInputBuffers(CommandKey buildKey) {
      return m_InputBuffersByBuildKey[buildKey];
    }

  private:
    std::unordered_map<CommandKey, std::vector<InputBuffer>> m_InputBuffersByBuildKey;
    std::mutex m_Mutex;

  protected:
    struct BufferInfo : public DumpInfo {
      ObjectKey ResourceKey;
      CommandKey BuildCallKey;
      bool IsMappable;
    };
    void DumpBuffer(DumpInfo& dumpInfo, void* data) override;
  };
  BufferInputDump m_BufferInputDump;

private:
  void RestoreTileMappings(ObjectKey bufferKey,
                           ReservedResourcesService::TiledResource& tiledResource);
  size_t RestoreBuffer(const BufferInputDump::InputBuffer& restoreInfo, size_t uploadBufferOffset);
};

} // namespace DirectX
} // namespace gits
