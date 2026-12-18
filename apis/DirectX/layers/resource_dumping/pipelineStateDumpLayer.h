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
#include "pipelineStateInstrumentation.h"
#include "stateObjectTracker.h"
#include "keyUtils.h"
#include "descriptorHeapTracker.h"
#include "descriptorRootSignatureService.h"
#include "gpuExecutionTracker.h"
#include "resourceStateTracker.h"
#include "capturePlayerGpuAddressService.h"
#include "capturePlayerDescriptorHandleService.h"

#include <memory>
#include <optional>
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

  // Makes a dumped DispatchRays run with instrumented shaders. Called by
  // PipelineStateInstrumentationLayer once the shader tables of the command are replaced by the
  // copies patched for the replay.
  void BeginDispatchRaysInstrumentation(ID3D12GraphicsCommandList4DispatchRaysCommand& c);
  // Does the same for a dumped ExecuteIndirect, once its argument buffer is replaced by the copy
  // patched for the replay. The command signature of the command is replaced for the call if it
  // sets root arguments.
  // desc - DispatchRays arguments of the command with the shader tables replaced by the copies
  // patched for the replay, null if there are none
  void BeginExecuteIndirectInstrumentation(ID3D12GraphicsCommandListExecuteIndirectCommand& c,
                                           const D3D12_DISPATCH_RAYS_DESC* desc);

private:
  GraphicsPipelineState* GetGraphicsState(ObjectKey commandListKey) {
    auto& states = m_GraphicsPipelineStates[commandListKey];
    if (states.empty()) {
      states.emplace_back(std::make_unique<GraphicsPipelineState>(m_DescriptorService));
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

  // Objects set on a command list, as the commands are replayed with
  struct CommandListObjects {
    ObjectKey PipelineStateKey{};
    ID3D12PipelineState* PipelineState{};
    ID3D12StateObject* StateObject{};
    ID3D12RootSignature* GraphicsRootSignature{};
    ID3D12RootSignature* ComputeRootSignature{};
    ObjectKey ResourceHeapKey{};
    ObjectKey SamplerHeapKey{};
  };

  // A dumped DispatchRays or ExecuteIndirect waiting for the layers handled after this one to
  // patch its buffers for the replay, which they set their own pipeline to do
  struct PendingCommand {
    CommandKey Key{};
    // The state dumped for the command, one of them is set
    GraphicsPipelineState* GraphicsState{};
    ComputePipelineState* ComputeState{};
    // Set for ExecuteIndirect
    const ExecuteIndirectCommandSignature* CommandSignature{};
    // DispatchRays arguments of the command as they are in the stream, set if it dispatches rays
    std::optional<D3D12_DISPATCH_RAYS_DESC> StreamDesc;
  };

  void DumpReadyStates();
  void SetInitialPipelineState(ObjectKey commandListKey,
                               ObjectKey pipelineStateKey,
                               ID3D12PipelineState* pipelineState);
  // Makes the command recorded next run with instrumented shaders
  // commandSignature - set for ExecuteIndirect
  template <typename State>
  void BeginInstrumentation(ID3D12GraphicsCommandList* commandList,
                            ObjectKey commandListKey,
                            const State& state,
                            bool compute,
                            const ExecuteIndirectCommandSignature* commandSignature = nullptr);
  // Returns the accesses of the command recorded with instrumented shaders, if any
  // bindings - root arguments to set back if the command changes them
  std::shared_ptr<ShaderAccesses> EndInstrumentation(
      ID3D12GraphicsCommandList* commandList,
      ObjectKey commandListKey,
      const PipelineBindingState* bindings = nullptr);
  // desc - DispatchRays arguments of the pending command as they are replayed, if it dispatches
  // rays
  void BeginPendingInstrumentation(ID3D12GraphicsCommandList* commandList,
                                   ObjectKey commandListKey,
                                   CommandKey key,
                                   bool skip,
                                   const char* commandName,
                                   const D3D12_DISPATCH_RAYS_DESC* desc);
  // Logs and returns the reason the shaders of a command are not instrumented
  std::shared_ptr<ShaderAccesses> GetNotInstrumented(const char* commandName,
                                                     CommandKey key,
                                                     const std::string& error);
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
  std::unordered_map<ObjectKey, std::unique_ptr<D3D12_PIPELINE_STATE_STREAM_DESC_Argument>>
      m_PipelineStateDescs;
  std::unordered_map<ObjectKey, D3D12_DESCRIPTOR_HEAP_DESC> m_DescriptorHeaps;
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

  // Set if shaders of the dumped commands are instrumented
  std::unique_ptr<PipelineStateInstrumentation> m_Instrumentation;
  std::unordered_map<ObjectKey, CommandListObjects> m_CommandListObjects;
  // Commands being recorded with instrumented shaders, by command list
  std::unordered_map<ObjectKey, PipelineStateInstrumentation::Command> m_InstrumentedCommands;
  std::unordered_map<ObjectKey, PendingCommand> m_PendingCommands;
  // Command signatures of the stream replaced for the ExecuteIndirect calls being recorded with
  // instrumented shaders, by command list
  std::unordered_map<ObjectKey, ID3D12CommandSignature*> m_StreamCommandSignatures;
};

} // namespace DirectX
} // namespace gits
