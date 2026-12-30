// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "graphicsPipelineState.h"
#include "computePipelineState.h"
#include "pipelineStateBufferReadback.h"
#include "pipelineStateInstrumentationService.h"
#include "stateObjectTracker.h"
#include "keyUtils.h"
#include "descriptorHeapTracker.h"
#include "descriptorRootSignatureService.h"
#include "gpuExecutionTracker.h"
#include "resourceStateTracker.h"
#include "capturePlayerGpuAddressService.h"
#include "capturePlayerDescriptorHandleService.h"

#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gits {
namespace DirectX {

class PipelineStateDumpLayer : public Layer {
public:
  PipelineStateDumpLayer();
  ~PipelineStateDumpLayer();
  PipelineStateDumpLayer(const PipelineStateDumpLayer&) = delete;
  PipelineStateDumpLayer& operator=(const PipelineStateDumpLayer&) = delete;

  void Post(IUnknownReleaseCommand& c) override;
  void Post(IUnknownQueryInterfaceCommand& c) override;
  void Pre(D3D12CreateDeviceCommand& c) override;
  void Pre(ID3D12DeviceFactoryCreateDeviceCommand& c) override;
  void Post(ID3D12DeviceCreateGraphicsPipelineStateCommand& c) override;
  void Post(ID3D12DeviceCreateComputePipelineStateCommand& c) override;
  void Post(INTC_D3D12_CreateComputePipelineStateCommand& c) override;
  void Post(ID3D12Device2CreatePipelineStateCommand& c) override;
  void Post(ID3D12PipelineLibraryLoadGraphicsPipelineCommand& c) override;
  void Post(ID3D12PipelineLibraryLoadComputePipelineCommand& c) override;
  void Post(ID3D12PipelineLibrary1LoadPipelineCommand& c) override;
  void Post(ID3D12Device5CreateStateObjectCommand& c) override;
  void Post(ID3D12Device7AddToStateObjectCommand& c) override;
  void Pre(ID3D12StateObjectPropertiesGetShaderIdentifierCommand& c) override;
  void Post(ID3D12DeviceCreateRootSignatureCommand& c) override;
  void Post(ID3D12DeviceCreateCommandSignatureCommand& c) override;
  void Post(ID3D12DeviceCreateDescriptorHeapCommand& c) override;
  void Pre(ID3D12DescriptorHeapGetGPUDescriptorHandleForHeapStartCommand& c) override;
  void Post(ID3D12DeviceCreateCommittedResourceCommand& c) override;
  void Post(ID3D12Device4CreateCommittedResource1Command& c) override;
  void Post(ID3D12Device8CreateCommittedResource2Command& c) override;
  void Post(ID3D12Device10CreateCommittedResource3Command& c) override;
  void Post(ID3D12Device16CreateCommittedResource4Command& c) override;
  void Post(INTC_D3D12_CreateCommittedResourceCommand& c) override;
  void Post(ID3D12DeviceCreatePlacedResourceCommand& c) override;
  void Post(ID3D12Device8CreatePlacedResource1Command& c) override;
  void Post(ID3D12Device10CreatePlacedResource2Command& c) override;
  void Post(ID3D12Device16CreatePlacedResource3Command& c) override;
  void Post(INTC_D3D12_CreatePlacedResourceCommand& c) override;
  void Post(ID3D12DeviceCreateReservedResourceCommand& c) override;
  void Post(ID3D12Device4CreateReservedResource1Command& c) override;
  void Post(ID3D12Device10CreateReservedResource2Command& c) override;
  void Post(INTC_D3D12_CreateReservedResourceCommand& c) override;
  void Pre(ID3D12ResourceGetGPUVirtualAddressCommand& c) override;
  void Post(ID3D12ResourceGetGPUVirtualAddressCommand& c) override;
  void Post(ID3D12GraphicsCommandListResourceBarrierCommand& c) override;
  void Post(ID3D12GraphicsCommandList7BarrierCommand& c) override;
  void Post(ID3D12GraphicsCommandList11WaitBarrierCommand& c) override;
  void Post(ID3D12GraphicsCommandList11SignalBarrierCommand& c) override;
  void Post(ID3D12DeviceCreateRenderTargetViewCommand& c) override;
  void Post(ID3D12DeviceCreateDepthStencilViewCommand& c) override;
  void Post(ID3D12Device15TryCreateRenderTargetViewCommand& c) override;
  void Post(ID3D12Device15TryCreateDepthStencilViewCommand& c) override;
  void Post(ID3D12DeviceCreateShaderResourceViewCommand& c) override;
  void Post(ID3D12DeviceCreateUnorderedAccessViewCommand& c) override;
  void Post(ID3D12DeviceCreateConstantBufferViewCommand& c) override;
  void Post(ID3D12Device15TryCreateShaderResourceViewCommand& c) override;
  void Post(ID3D12Device15TryCreateUnorderedAccessViewCommand& c) override;
  void Post(ID3D12Device15TryCreateConstantBufferViewCommand& c) override;
  void Post(ID3D12DeviceCreateSamplerCommand& c) override;
  void Post(ID3D12DeviceCopyDescriptorsSimpleCommand& c) override;
  void Post(ID3D12DeviceCopyDescriptorsCommand& c) override;
  void Post(ID3D12DeviceCreateCommandListCommand& c) override;
  void Post(ID3D12GraphicsCommandListResetCommand& c) override;
  void Post(ID3D12GraphicsCommandListClearStateCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetPipelineStateCommand& c) override;
  void Post(ID3D12GraphicsCommandList4SetPipelineState1Command& c) override;
  void Pre(ID3D12GraphicsCommandListDrawInstancedCommand& c) override;
  void Post(ID3D12GraphicsCommandListDrawInstancedCommand& c) override;
  void Pre(ID3D12GraphicsCommandListDrawIndexedInstancedCommand& c) override;
  void Post(ID3D12GraphicsCommandListDrawIndexedInstancedCommand& c) override;
  void Pre(ID3D12GraphicsCommandListDispatchCommand& c) override;
  void Post(ID3D12GraphicsCommandListDispatchCommand& c) override;
  void Pre(ID3D12GraphicsCommandList4DispatchRaysCommand& c) override;
  void Post(ID3D12GraphicsCommandList4DispatchRaysCommand& c) override;
  void Pre(ID3D12GraphicsCommandListExecuteIndirectCommand& c) override;
  void Post(ID3D12GraphicsCommandListExecuteIndirectCommand& c) override;
  void Post(ID3D12CommandQueueExecuteCommandListsCommand& c) override;
  void Post(ID3D12CommandQueueWaitCommand& c) override;
  void Post(ID3D12CommandQueueSignalCommand& c) override;
  void Post(ID3D12FenceSignalCommand& c) override;
  void Post(ID3D12DeviceCreateFenceCommand& c) override;
  void Post(ID3D12Device3EnqueueMakeResidentCommand& c) override;
  void Post(IDStorageQueueEnqueueSignalCommand& c) override;
  void Post(IDStorageQueue3EnqueueRequestsCommand& c) override;
  void Post(IDStorageQueueSubmitCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetDescriptorHeapsCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetPredicationCommand& c) override;
  void Post(ID3D12GraphicsCommandListIASetIndexBufferCommand& c) override;
  void Post(ID3D12GraphicsCommandListIASetVertexBuffersCommand& c) override;
  void Post(ID3D12GraphicsCommandListIASetPrimitiveTopologyCommand& c) override;
  void Post(ID3D12GraphicsCommandListOMSetBlendFactorCommand& c) override;
  void Post(ID3D12GraphicsCommandListOMSetRenderTargetsCommand& c) override;
  void Post(ID3D12GraphicsCommandListOMSetStencilRefCommand& c) override;
  void Post(ID3D12GraphicsCommandListRSSetScissorRectsCommand& c) override;
  void Post(ID3D12GraphicsCommandListRSSetViewportsCommand& c) override;
  void Post(ID3D12GraphicsCommandListSOSetTargetsCommand& c) override;
  void Post(ID3D12GraphicsCommandList4BeginRenderPassCommand& c) override;
  void Post(ID3D12GraphicsCommandList4EndRenderPassCommand& c) override;
  void Post(ID3D12GraphicsCommandList1OMSetDepthBoundsCommand& c) override;
  void Post(ID3D12GraphicsCommandList8OMSetFrontAndBackStencilRefCommand& c) override;
  void Post(ID3D12GraphicsCommandList9RSSetDepthBiasCommand& c) override;
  void Post(ID3D12GraphicsCommandList9IASetIndexBufferStripCutValueCommand& c) override;
  void Post(ID3D12GraphicsCommandList5RSSetShadingRateCommand& c) override;
  void Post(ID3D12GraphicsCommandList5RSSetShadingRateImageCommand& c) override;
  void Post(ID3D12GraphicsCommandList1SetSamplePositionsCommand& c) override;
  void Post(ID3D12GraphicsCommandList1SetViewInstanceMaskCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetGraphicsRootSignatureCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetGraphicsRoot32BitConstantCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetGraphicsRoot32BitConstantsCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetGraphicsRootConstantBufferViewCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetGraphicsRootUnorderedAccessViewCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetGraphicsRootShaderResourceViewCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetGraphicsRootDescriptorTableCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetComputeRootSignatureCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetComputeRoot32BitConstantCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetComputeRoot32BitConstantsCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetComputeRootConstantBufferViewCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetComputeRootUnorderedAccessViewCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetComputeRootShaderResourceViewCommand& c) override;
  void Post(ID3D12GraphicsCommandListSetComputeRootDescriptorTableCommand& c) override;

  // Used by PipelineStateInstrumentationLayer to instrument the dumped DispatchRays and
  // ExecuteIndirect calls once their buffers are patched for the replay
  PipelineStateInstrumentationService& GetInstrumentationService() {
    return m_InstrumentationService;
  }

private:
  GraphicsPipelineState* GetGraphicsState(ObjectKey commandListKey) {
    auto& states = m_GraphicsPipelineStates[commandListKey];
    if (states.empty()) {
      states.emplace_back(
          std::make_unique<GraphicsPipelineState>(m_DescriptorService, m_DumpOnlyUsedBindings));
    }
    return states.back().get();
  }
  ComputePipelineState* GetComputeState(ObjectKey commandListKey) {
    auto& states = m_ComputePipelineStates[commandListKey];
    if (states.empty()) {
      states.emplace_back(
          std::make_unique<ComputePipelineState>(m_DescriptorService, m_DumpOnlyUsedBindings));
    }
    return states.back().get();
  }

private:
  struct PipelineStatesDump : public GpuExecutionTracker::Executable {
    std::vector<std::unique_ptr<GraphicsPipelineState>> GraphicsStates;
    std::vector<std::unique_ptr<ComputePipelineState>> ComputeStates;
  };

  void DumpReadyStates();
  void SetInitialPipelineState(ObjectKey commandListKey, ObjectKey pipelineStateKey);
  // Sets the pipeline state to the states of the command list, along with its description if
  // the pipeline state is tracked
  void SetPipelineStateDesc(ObjectKey commandListKey, ObjectKey pipelineStateKey);
  template <typename Command, typename State>
  void AddBuffer(Command& c, State initialState, ObjectKey heapKey = {});
  std::shared_ptr<ExecuteIndirectArguments> StageExecuteIndirectArguments(
      ID3D12GraphicsCommandListExecuteIndirectCommand& c, unsigned byteStride);
  // desc - DispatchRays arguments the stream holds for the command, null if there are none
  DispatchRaysState StageExecuteIndirectDispatchRays(
      ID3D12GraphicsCommandListExecuteIndirectCommand& c, const D3D12_DISPATCH_RAYS_DESC* desc);
  // bufferKey, bufferOffset - location of the shader table, looked up by the address if not set
  ShaderTable StageShaderTable(ID3D12GraphicsCommandList* commandList,
                               CommandKey key,
                               const char* commandName,
                               const char* name,
                               D3D12_GPU_VIRTUAL_ADDRESS startAddress,
                               UINT64 sizeInBytes,
                               UINT64 strideInBytes,
                               ObjectKey bufferKey = {},
                               UINT64 bufferOffset = 0);
  void LoadExecuteIndirectDispatchRays();

private:
  DescriptorHeapTracker m_DescriptorService;
  DescriptorRootSignatureService m_RootSignatureService;
  bool m_DumpOnlyUsedBindings{};
  std::unordered_map<ObjectKey, std::vector<std::unique_ptr<GraphicsPipelineState>>>
      m_GraphicsPipelineStates;
  std::unordered_map<ObjectKey, std::vector<std::unique_ptr<ComputePipelineState>>>
      m_ComputePipelineStates;
  std::wstring m_DumpDir;
  ConfigKeySet m_CommandKeys;
  GpuExecutionTracker m_GpuExecutionTracker;

  std::unordered_map<ObjectKey, std::unique_ptr<D3D12_GRAPHICS_PIPELINE_STATE_DESC_Argument>>
      m_GraphicsPipelineStateDescs;
  std::unordered_map<ObjectKey, std::unique_ptr<D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument>>
      m_ComputePipelineStateDescs;
  // Compute pipeline states created with Intel extensions
  std::unordered_map<ObjectKey,
                     std::unique_ptr<PointerArgument<INTC_D3D12_COMPUTE_PIPELINE_STATE_DESC>>>
      m_IntelComputePipelineStateDescs;
  std::unordered_map<ObjectKey, std::unique_ptr<D3D12_PIPELINE_STATE_STREAM_DESC_Argument>>
      m_PipelineStateDescs;
  std::unordered_map<ObjectKey, D3D12_ROOT_SIGNATURE_DESC2*> m_RootSignatures;
  StateObjectTracker m_StateObjectTracker;

  std::unordered_map<ObjectKey, ExecuteIndirectCommandSignature> m_CommandSignatures;
  // DispatchRays arguments of ExecuteIndirect calls, which are in argument buffers and so are
  // recorded along with the stream. One per call, as for the replay.
  std::unordered_map<CommandKey, D3D12_DISPATCH_RAYS_DESC> m_ExecuteIndirectDispatchRays;
  std::unordered_set<ObjectKey> m_BufferKeys;
  ResourceStateTracker m_ResourceStateTracker;
  CapturePlayerGpuAddressService m_GpuAddressService;
  CapturePlayerDescriptorHandleService m_DescriptorHandleService;
  PipelineStateBufferReadback m_BufferReadback;

  // Declared last, as it refers to the objects tracked above
  PipelineStateInstrumentationService m_InstrumentationService;
};

} // namespace DirectX
} // namespace gits
