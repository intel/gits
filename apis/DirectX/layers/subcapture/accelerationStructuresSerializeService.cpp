// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "accelerationStructuresSerializeService.h"
#include "stateTrackingService.h"
#include "analyzerResults.h"
#include "resourceResidencyService.h"
#include "arguments.h"
#include "commandSerializersAuto.h"
#include "commandSerializersCustom.h"
#include "log.h"
#include "configurationLib.h"

#include <algorithm>

namespace gits {
namespace DirectX {

namespace {

// serialized data of several acceleration structures is restored with one upload buffer
constexpr UINT64 MaxBatchSize = 256ull * 1024 * 1024;

UINT64 AlignSerializedSize(UINT64 size) {
  constexpr UINT64 alignment = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BYTE_ALIGNMENT;
  return (size + alignment - 1) & ~(alignment - 1);
}

D3D12_HEAP_PROPERTIES GetHeapProperties(D3D12_HEAP_TYPE type) {
  D3D12_HEAP_PROPERTIES heapProperties{};
  heapProperties.Type = type;
  heapProperties.CPUPageProperty = D3D12_CPU_PAGE_PROPERTY_UNKNOWN;
  heapProperties.MemoryPoolPreference = D3D12_MEMORY_POOL_UNKNOWN;
  heapProperties.CreationNodeMask = 1;
  heapProperties.VisibleNodeMask = 1;
  return heapProperties;
}

D3D12_RESOURCE_DESC GetBufferDesc(UINT64 width, D3D12_RESOURCE_FLAGS flags) {
  D3D12_RESOURCE_DESC resourceDesc{};
  resourceDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  resourceDesc.Alignment = 0;
  resourceDesc.Width = width;
  resourceDesc.Height = 1;
  resourceDesc.DepthOrArraySize = 1;
  resourceDesc.MipLevels = 1;
  resourceDesc.Format = DXGI_FORMAT_UNKNOWN;
  resourceDesc.SampleDesc.Count = 1;
  resourceDesc.SampleDesc.Quality = 0;
  resourceDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  resourceDesc.Flags = flags;
  return resourceDesc;
}

void CheckResult(HRESULT hr) {
  GITS_ASSERT(hr != E_OUTOFMEMORY,
              "Subcapture - Out of GPU memory while serializing acceleration structures.");
  GITS_ASSERT(hr == S_OK);
}

void RecordTransitionToCopySource(ID3D12GraphicsCommandList* commandList,
                                  ID3D12Resource* resource) {
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
  barrier.Transition.pResource = resource;
  barrier.Transition.Subresource = 0;
  barrier.Transition.StateBefore = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
  barrier.Transition.StateAfter = D3D12_RESOURCE_STATE_COPY_SOURCE;
  commandList->ResourceBarrier(1, &barrier);
}

} // namespace

AccelerationStructuresSerializeService::AccelerationStructuresSerializeService(
    StateTrackingService& stateService, SubcaptureRecorder& recorder)
    : m_StateService(stateService), m_Recorder(recorder) {
  m_SerializeMode =
      Configurator::Get().common.player.subcapture.directx.serializeAccelerationStructures;
  GITS_ASSERT(!m_SerializeMode || Configurator::Get().common.player.subcapture.optimize,
              "Subcapture - SerializeAccelerationStructures requires Optimize");
}

void AccelerationStructuresSerializeService::BuildAccelerationStructure(
    ID3D12GraphicsCommandList4BuildRaytracingAccelerationStructureCommand& c) {
  AddAccelerationStructure(
      c.Key, {c.m_pDesc.DestAccelerationStructureKey, c.m_pDesc.DestAccelerationStructureOffset});
}

void AccelerationStructuresSerializeService::CopyAccelerationStructure(
    ID3D12GraphicsCommandList4CopyRaytracingAccelerationStructureCommand& c) {
  AddAccelerationStructure(c.Key, {c.m_DestAccelerationStructureData.InterfaceKey,
                                   c.m_DestAccelerationStructureData.Offset});
}

void AccelerationStructuresSerializeService::AddAccelerationStructure(CommandKey callKey,
                                                                      const Location& dest) {
  if (m_SerializeMode &&
      m_StateService.GetAnalyzerResults().SerializeAccelerationStructure(callKey)) {
    m_AccelerationStructures[dest] = callKey;
  }
}

void AccelerationStructuresSerializeService::DestroyResource(ObjectKey resourceKey) {
  if (!m_SerializeMode) {
    return;
  }
  for (auto it = m_AccelerationStructures.lower_bound({resourceKey, 0});
       it != m_AccelerationStructures.end() && it->first.first == resourceKey;) {
    it = m_AccelerationStructures.erase(it);
  }
}

void AccelerationStructuresSerializeService::RestoreAccelerationStructures() {
  if (!m_SerializeMode || m_AccelerationStructures.empty()) {
    return;
  }

  std::vector<AccelerationStructure> accelerationStructures;
  accelerationStructures.reserve(m_AccelerationStructures.size());
  for (auto it = m_AccelerationStructures.begin(); it != m_AccelerationStructures.end(); ++it) {
    const Location& location = it->first;
    ResourceState* state = static_cast<ResourceState*>(m_StateService.GetState(location.first));
    GITS_ASSERT(state && state->Object);
    ID3D12Resource* resource = static_cast<ID3D12Resource*>(state->Object);
    auto next = std::next(it);
    UINT64 end = next != m_AccelerationStructures.end() && next->first.first == location.first
                     ? next->first.second
                     : resource->GetDesc().Width;
    AccelerationStructure accelerationStructure{};
    accelerationStructure.CallKey = it->second;
    accelerationStructure.Dest = location;
    accelerationStructure.Address = resource->GetGPUVirtualAddress() + location.second;
    accelerationStructure.MaxDeserializedSize = end - location.second;
    accelerationStructures.push_back(accelerationStructure);
  }
  std::sort(accelerationStructures.begin(), accelerationStructures.end(),
            [](const AccelerationStructure& a, const AccelerationStructure& b) {
              return a.CallKey < b.CallKey;
            });

  CreateLiveObjects();
  QuerySerializedSizes(accelerationStructures);
  RecordObjects();

  auto begin = accelerationStructures.begin();
  while (begin != accelerationStructures.end()) {
    UINT64 batchSize = 0;
    auto end = begin;
    while (end != accelerationStructures.end() &&
           (end == begin || batchSize + AlignSerializedSize(end->SerializedSize) <= MaxBatchSize)) {
      end->BatchOffset = batchSize;
      batchSize += AlignSerializedSize(end->SerializedSize);
      ++end;
    }
    RestoreBatch(begin, end, batchSize);
    begin = end;
  }

  RecordReleaseObjects();
  m_CommandList.Reset();
  m_CommandAllocator.Reset();
  m_CommandQueue.Reset();
  m_Fence.Reset();

  LOG_INFO << "Subcapture - " << accelerationStructures.size()
           << " acceleration structures restored by serialization";
}

void AccelerationStructuresSerializeService::CreateLiveObjects() {
  D3D12_COMMAND_QUEUE_DESC commandQueueDesc{};
  commandQueueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  HRESULT hr = m_Device->CreateCommandQueue(&commandQueueDesc, IID_PPV_ARGS(&m_CommandQueue));
  GITS_ASSERT(hr == S_OK);
  hr = m_Device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                        IID_PPV_ARGS(&m_CommandAllocator));
  GITS_ASSERT(hr == S_OK);
  hr = m_Device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_CommandAllocator.Get(),
                                   nullptr, IID_PPV_ARGS(&m_CommandList));
  GITS_ASSERT(hr == S_OK);
  hr = m_Device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&m_Fence));
  GITS_ASSERT(hr == S_OK);
}

void AccelerationStructuresSerializeService::ExecuteAndWait() {
  HRESULT hr = m_CommandList->Close();
  CheckResult(hr);
  ID3D12CommandList* commandLists[] = {m_CommandList.Get()};
  m_CommandQueue->ExecuteCommandLists(1, commandLists);
  hr = m_CommandQueue->Signal(m_Fence.Get(), ++m_CurrentFenceValue);
  GITS_ASSERT(hr == S_OK);
  hr = m_Fence->SetEventOnCompletion(m_CurrentFenceValue, nullptr);
  GITS_ASSERT(hr == S_OK);
  GITS_ASSERT(m_Device->GetDeviceRemovedReason() == S_OK,
              "Device removed while serializing acceleration structures");

  hr = m_CommandAllocator->Reset();
  GITS_ASSERT(hr == S_OK);
  hr = m_CommandList->Reset(m_CommandAllocator.Get(), nullptr);
  GITS_ASSERT(hr == S_OK);
}

void AccelerationStructuresSerializeService::QuerySerializedSizes(
    std::vector<AccelerationStructure>& accelerationStructures) {
  using SerializationDesc =
      D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_SERIALIZATION_DESC;
  const UINT64 infoSize = sizeof(SerializationDesc) * accelerationStructures.size();

  D3D12_HEAP_PROPERTIES heapProperties = GetHeapProperties(D3D12_HEAP_TYPE_DEFAULT);
  D3D12_RESOURCE_DESC resourceDesc =
      GetBufferDesc(infoSize, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  Microsoft::WRL::ComPtr<ID3D12Resource> infoResource;
  HRESULT hr = m_Device->CreateCommittedResource(
      &heapProperties, D3D12_HEAP_FLAG_NONE, &resourceDesc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
      nullptr, IID_PPV_ARGS(&infoResource));
  CheckResult(hr);

  heapProperties = GetHeapProperties(D3D12_HEAP_TYPE_READBACK);
  resourceDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
  Microsoft::WRL::ComPtr<ID3D12Resource> infoReadbackResource;
  hr = m_Device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &resourceDesc,
                                         D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                         IID_PPV_ARGS(&infoReadbackResource));
  CheckResult(hr);

  std::vector<D3D12_GPU_VIRTUAL_ADDRESS> addresses;
  addresses.reserve(accelerationStructures.size());
  for (const AccelerationStructure& accelerationStructure : accelerationStructures) {
    addresses.push_back(accelerationStructure.Address);
  }

  D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC desc{};
  desc.InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_SERIALIZATION;
  desc.DestBuffer = infoResource->GetGPUVirtualAddress();
  m_CommandList->EmitRaytracingAccelerationStructurePostbuildInfo(&desc, addresses.size(),
                                                                  addresses.data());
  RecordTransitionToCopySource(m_CommandList.Get(), infoResource.Get());
  m_CommandList->CopyResource(infoReadbackResource.Get(), infoResource.Get());
  ExecuteAndWait();

  SerializationDesc* infos{};
  D3D12_RANGE readRange{0, infoSize};
  hr = infoReadbackResource->Map(0, &readRange, reinterpret_cast<void**>(&infos));
  GITS_ASSERT(hr == S_OK);
  for (size_t i = 0; i < accelerationStructures.size(); ++i) {
    GITS_ASSERT(!infos[i].NumBottomLevelAccelerationStructurePointers,
                "Acceleration structure referencing other acceleration structures or opacity "
                "micromap arrays cannot be restored by serialization");
    GITS_ASSERT(infos[i].SerializedSizeInBytes);
    accelerationStructures[i].SerializedSize = infos[i].SerializedSizeInBytes;
  }
  D3D12_RANGE writtenRange{};
  infoReadbackResource->Unmap(0, &writtenRange);
}

void AccelerationStructuresSerializeService::RestoreBatch(
    std::vector<AccelerationStructure>::iterator begin,
    std::vector<AccelerationStructure>::iterator end,
    UINT64 batchSize) {

  // serialize acceleration structures

  D3D12_HEAP_PROPERTIES heapProperties = GetHeapProperties(D3D12_HEAP_TYPE_DEFAULT);
  D3D12_RESOURCE_DESC resourceDesc =
      GetBufferDesc(batchSize, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS);
  Microsoft::WRL::ComPtr<ID3D12Resource> serializedResource;
  HRESULT hr = m_Device->CreateCommittedResource(
      &heapProperties, D3D12_HEAP_FLAG_NONE, &resourceDesc, D3D12_RESOURCE_STATE_UNORDERED_ACCESS,
      nullptr, IID_PPV_ARGS(&serializedResource));
  CheckResult(hr);

  heapProperties = GetHeapProperties(D3D12_HEAP_TYPE_READBACK);
  resourceDesc.Flags = D3D12_RESOURCE_FLAG_NONE;
  Microsoft::WRL::ComPtr<ID3D12Resource> serializedReadbackResource;
  hr = m_Device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &resourceDesc,
                                         D3D12_RESOURCE_STATE_COPY_DEST, nullptr,
                                         IID_PPV_ARGS(&serializedReadbackResource));
  CheckResult(hr);

  D3D12_GPU_VIRTUAL_ADDRESS serializedAddress = serializedResource->GetGPUVirtualAddress();
  for (auto it = begin; it != end; ++it) {
    m_CommandList->CopyRaytracingAccelerationStructure(
        serializedAddress + it->BatchOffset, it->Address,
        D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_SERIALIZE);
  }
  RecordTransitionToCopySource(m_CommandList.Get(), serializedResource.Get());
  m_CommandList->CopyBufferRegion(serializedReadbackResource.Get(), 0, serializedResource.Get(), 0,
                                  batchSize);
  ExecuteAndWait();

  void* serializedData{};
  D3D12_RANGE readRange{0, batchSize};
  hr = serializedReadbackResource->Map(0, &readRange, &serializedData);
  GITS_ASSERT(hr == S_OK);
  for (auto it = begin; it != end; ++it) {
    auto* header = reinterpret_cast<D3D12_SERIALIZED_RAYTRACING_ACCELERATION_STRUCTURE_HEADER*>(
        static_cast<char*>(serializedData) + it->BatchOffset);
    GITS_ASSERT(header->DeserializedSizeInBytes <= it->MaxDeserializedSize,
                "Subcapture - Deserialized acceleration structure would not fit in place of the "
                "original one. Subcapture without SerializeAccelerationStructures.");
  }

  // create destination resources and upload serialized data in subcaptured stream

  ResourceResidencyService residencyService(m_StateService, m_DeviceKey);
  for (auto it = begin; it != end; ++it) {
    ObjectKey destKey = it->Dest.first;
    m_StateService.RestoreState(destKey);
    static_cast<ResourceState*>(m_StateService.GetState(destKey))->IsRtas = true;
    residencyService.AddResource(destKey);
  }

  ObjectKey uploadResourceKey = m_StateService.GetUniqueObjectKey();
  heapProperties = GetHeapProperties(D3D12_HEAP_TYPE_UPLOAD);
  ID3D12DeviceCreateCommittedResourceCommand createUploadResource;
  createUploadResource.Key = m_StateService.GetUniqueCommandKey();
  createUploadResource.m_Object.Key = m_DeviceKey;
  createUploadResource.m_pHeapProperties.Value = &heapProperties;
  createUploadResource.m_HeapFlags.Value = D3D12_HEAP_FLAG_NONE;
  createUploadResource.m_pDesc.Value = &resourceDesc;
  createUploadResource.m_InitialResourceState.Value = D3D12_RESOURCE_STATE_GENERIC_READ;
  createUploadResource.m_pOptimizedClearValue.Value = nullptr;
  createUploadResource.m_riidResource.Value = IID_ID3D12Resource;
  createUploadResource.m_ppvResource.Key = uploadResourceKey;
  m_Recorder.Record(ID3D12DeviceCreateCommittedResourceSerializer(createUploadResource));

  ID3D12ResourceMapCommand mapCommand;
  mapCommand.Key = m_StateService.GetUniqueCommandKey();
  mapCommand.m_Object.Key = uploadResourceKey;
  mapCommand.m_Subresource.Value = 0;
  mapCommand.m_pReadRange.Value = nullptr;
  mapCommand.m_ppData.CaptureValue = m_StateService.GetUniqueFakePointer();
  mapCommand.m_ppData.Value = &mapCommand.m_ppData.CaptureValue;
  m_Recorder.Record(ID3D12ResourceMapSerializer(mapCommand));

  MappedDataMetaCommand metaCommand;
  metaCommand.Key = m_StateService.GetUniqueCommandKey();
  metaCommand.m_resource.Key = uploadResourceKey;
  metaCommand.m_mappedAddress.Value = mapCommand.m_ppData.CaptureValue;
  metaCommand.m_offset.Value = 0;
  metaCommand.m_data.Value = serializedData;
  metaCommand.m_data.Size = batchSize;
  m_Recorder.Record(MappedDataMetaSerializer(metaCommand));

  ID3D12ResourceUnmapCommand unmapCommand;
  unmapCommand.Key = m_StateService.GetUniqueCommandKey();
  unmapCommand.m_Object.Key = uploadResourceKey;
  unmapCommand.m_Subresource.Value = 0;
  unmapCommand.m_pWrittenRange.Value = nullptr;
  m_Recorder.Record(ID3D12ResourceUnmapSerializer(unmapCommand));

  D3D12_RANGE writtenRange{};
  serializedReadbackResource->Unmap(0, &writtenRange);

  // deserialize acceleration structures in subcaptured stream

  residencyService.RecordMakeResident();
  for (auto it = begin; it != end; ++it) {
    ResourceState* destState = static_cast<ResourceState*>(m_StateService.GetState(it->Dest.first));
    ID3D12GraphicsCommandList4CopyRaytracingAccelerationStructureCommand copyCommand;
    copyCommand.Key = m_StateService.GetUniqueCommandKey();
    copyCommand.m_Object.Key = m_CommandListKey;
    copyCommand.m_DestAccelerationStructureData.Value =
        destState->GpuVirtualAddress ? destState->GpuVirtualAddress + it->Dest.second : 0;
    copyCommand.m_DestAccelerationStructureData.InterfaceKey = it->Dest.first;
    copyCommand.m_DestAccelerationStructureData.Offset = it->Dest.second;
    copyCommand.m_SourceAccelerationStructureData.InterfaceKey = uploadResourceKey;
    copyCommand.m_SourceAccelerationStructureData.Offset = static_cast<unsigned>(it->BatchOffset);
    copyCommand.m_Mode.Value = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_DESERIALIZE;
    m_Recorder.Record(
        ID3D12GraphicsCommandList4CopyRaytracingAccelerationStructureSerializer(copyCommand));
  }
  RecordExecuteCommandLists();
  residencyService.RecordEvict();

  IUnknownReleaseCommand releaseCommand;
  releaseCommand.Key = m_StateService.GetUniqueCommandKey();
  releaseCommand.m_Object.Key = uploadResourceKey;
  m_Recorder.Record(IUnknownReleaseSerializer(releaseCommand));
}

void AccelerationStructuresSerializeService::RecordObjects() {
  m_CommandQueueKey = m_StateService.GetUniqueObjectKey();
  D3D12_COMMAND_QUEUE_DESC commandQueueDesc{};
  commandQueueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  ID3D12DeviceCreateCommandQueueCommand createCommandQueue;
  createCommandQueue.Key = m_StateService.GetUniqueCommandKey();
  createCommandQueue.m_Object.Key = m_DeviceKey;
  createCommandQueue.m_pDesc.Value = &commandQueueDesc;
  createCommandQueue.m_riid.Value = IID_ID3D12CommandQueue;
  createCommandQueue.m_ppCommandQueue.Key = m_CommandQueueKey;
  m_Recorder.Record(ID3D12DeviceCreateCommandQueueSerializer(createCommandQueue));

  m_CommandAllocatorKey = m_StateService.GetUniqueObjectKey();
  ID3D12DeviceCreateCommandAllocatorCommand createCommandAllocator;
  createCommandAllocator.Key = m_StateService.GetUniqueCommandKey();
  createCommandAllocator.m_Object.Key = m_DeviceKey;
  createCommandAllocator.m_type.Value = D3D12_COMMAND_LIST_TYPE_DIRECT;
  createCommandAllocator.m_riid.Value = IID_ID3D12CommandAllocator;
  createCommandAllocator.m_ppCommandAllocator.Key = m_CommandAllocatorKey;
  m_Recorder.Record(ID3D12DeviceCreateCommandAllocatorSerializer(createCommandAllocator));

  m_CommandListKey = m_StateService.GetUniqueObjectKey();
  ID3D12DeviceCreateCommandListCommand createCommandList;
  createCommandList.Key = m_StateService.GetUniqueCommandKey();
  createCommandList.m_Object.Key = m_DeviceKey;
  createCommandList.m_nodeMask.Value = 0;
  createCommandList.m_pCommandAllocator.Key = m_CommandAllocatorKey;
  createCommandList.m_type.Value = D3D12_COMMAND_LIST_TYPE_DIRECT;
  createCommandList.m_pInitialState.Value = nullptr;
  createCommandList.m_riid.Value = IID_ID3D12GraphicsCommandList4;
  createCommandList.m_ppCommandList.Key = m_CommandListKey;
  m_Recorder.Record(ID3D12DeviceCreateCommandListSerializer(createCommandList));

  m_FenceKey = m_StateService.GetUniqueObjectKey();
  ID3D12DeviceCreateFenceCommand createFence;
  createFence.Key = m_StateService.GetUniqueCommandKey();
  createFence.m_Object.Key = m_DeviceKey;
  createFence.m_InitialValue.Value = 0;
  createFence.m_Flags.Value = D3D12_FENCE_FLAG_NONE;
  createFence.m_riid.Value = IID_ID3D12Fence;
  createFence.m_ppFence.Key = m_FenceKey;
  m_Recorder.Record(ID3D12DeviceCreateFenceSerializer(createFence));
}

void AccelerationStructuresSerializeService::RecordReleaseObjects() {
  for (ObjectKey key : {m_FenceKey, m_CommandListKey, m_CommandAllocatorKey, m_CommandQueueKey}) {
    IUnknownReleaseCommand releaseCommand;
    releaseCommand.Key = m_StateService.GetUniqueCommandKey();
    releaseCommand.m_Object.Key = key;
    m_Recorder.Record(IUnknownReleaseSerializer(releaseCommand));
  }
}

void AccelerationStructuresSerializeService::RecordExecuteCommandLists() {
  ID3D12GraphicsCommandListCloseCommand commandListClose;
  commandListClose.Key = m_StateService.GetUniqueCommandKey();
  commandListClose.m_Object.Key = m_CommandListKey;
  m_Recorder.Record(ID3D12GraphicsCommandListCloseSerializer(commandListClose));

  ID3D12CommandQueueExecuteCommandListsCommand executeCommandLists;
  executeCommandLists.Key = m_StateService.GetUniqueCommandKey();
  executeCommandLists.m_Object.Key = m_CommandQueueKey;
  executeCommandLists.m_NumCommandLists.Value = 1;
  executeCommandLists.m_ppCommandLists.Value = reinterpret_cast<ID3D12CommandList**>(1);
  executeCommandLists.m_ppCommandLists.Size = 1;
  executeCommandLists.m_ppCommandLists.Keys.resize(1);
  executeCommandLists.m_ppCommandLists.Keys[0] = m_CommandListKey;
  m_Recorder.Record(ID3D12CommandQueueExecuteCommandListsSerializer(executeCommandLists));

  ID3D12CommandQueueSignalCommand commandQueueSignal;
  commandQueueSignal.Key = m_StateService.GetUniqueCommandKey();
  commandQueueSignal.m_Object.Key = m_CommandQueueKey;
  commandQueueSignal.m_pFence.Key = m_FenceKey;
  commandQueueSignal.m_Value.Value = ++m_RecordedFenceValue;
  m_Recorder.Record(ID3D12CommandQueueSignalSerializer(commandQueueSignal));

  ID3D12FenceGetCompletedValueCommand getCompletedValue;
  getCompletedValue.Key = m_StateService.GetUniqueCommandKey();
  getCompletedValue.m_Object.Key = m_FenceKey;
  getCompletedValue.m_Result.Value = m_RecordedFenceValue;
  m_Recorder.Record(ID3D12FenceGetCompletedValueSerializer(getCompletedValue));

  ID3D12CommandAllocatorResetCommand commandAllocatorReset;
  commandAllocatorReset.Key = m_StateService.GetUniqueCommandKey();
  commandAllocatorReset.m_Object.Key = m_CommandAllocatorKey;
  m_Recorder.Record(ID3D12CommandAllocatorResetSerializer(commandAllocatorReset));

  ID3D12GraphicsCommandListResetCommand commandListReset;
  commandListReset.Key = m_StateService.GetUniqueCommandKey();
  commandListReset.m_Object.Key = m_CommandListKey;
  commandListReset.m_pAllocator.Key = m_CommandAllocatorKey;
  commandListReset.m_pInitialState.Key = ObjectKey{};
  m_Recorder.Record(ID3D12GraphicsCommandListResetSerializer(commandListReset));
}

} // namespace DirectX
} // namespace gits
