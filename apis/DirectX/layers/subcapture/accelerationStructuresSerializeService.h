// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once
#include "arguments.h"

#include "subcaptureRecorder.h"
#include "commandsAuto.h"

#include <wrl/client.h>
#include <map>
#include <vector>

namespace gits {
namespace DirectX {

class StateTrackingService;

class AccelerationStructuresSerializeService {
public:
  AccelerationStructuresSerializeService(StateTrackingService& stateService,
                                         SubcaptureRecorder& recorder);
  void BuildAccelerationStructure(
      ID3D12GraphicsCommandList4BuildRaytracingAccelerationStructureCommand& c);
  void CopyAccelerationStructure(
      ID3D12GraphicsCommandList4CopyRaytracingAccelerationStructureCommand& c);
  void SetDevice(ID3D12Device* device, ObjectKey deviceKey) {
    m_Device = device;
    m_DeviceKey = deviceKey;
  }
  void RestoreAccelerationStructures();
  void DestroyResource(ObjectKey resourceKey);

private:
  // resource key and offset in resource
  using Location = std::pair<ObjectKey, unsigned>;

  struct AccelerationStructure {
    CommandKey CallKey{};
    Location Dest{};
    D3D12_GPU_VIRTUAL_ADDRESS Address{};
    // space up to the next serialized acceleration structure or the end of the resource
    UINT64 MaxDeserializedSize{};
    UINT64 SerializedSize{};
    UINT64 BatchOffset{};
  };

  void AddAccelerationStructure(CommandKey callKey, const Location& dest);
  void CreateLiveObjects();
  void RecordObjects();
  void RecordReleaseObjects();
  void ExecuteAndWait();
  void RecordExecuteCommandLists();
  void QuerySerializedSizes(std::vector<AccelerationStructure>& accelerationStructures);
  void RestoreBatch(std::vector<AccelerationStructure>::iterator begin,
                    std::vector<AccelerationStructure>::iterator end,
                    UINT64 batchSize);

private:
  StateTrackingService& m_StateService;
  SubcaptureRecorder& m_Recorder;
  bool m_SerializeMode{};
  std::map<Location, CommandKey> m_AccelerationStructures;

  ID3D12Device* m_Device{};
  ObjectKey m_DeviceKey{};
  Microsoft::WRL::ComPtr<ID3D12CommandQueue> m_CommandQueue;
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> m_CommandAllocator;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> m_CommandList;
  Microsoft::WRL::ComPtr<ID3D12Fence> m_Fence;
  UINT64 m_CurrentFenceValue{};

  ObjectKey m_CommandQueueKey{};
  ObjectKey m_CommandAllocatorKey{};
  ObjectKey m_CommandListKey{};
  ObjectKey m_FenceKey{};
  UINT64 m_RecordedFenceValue{};
};

} // namespace DirectX
} // namespace gits
