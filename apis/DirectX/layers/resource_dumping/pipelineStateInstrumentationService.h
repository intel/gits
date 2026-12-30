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
#include "pipelineStateInstrumentation.h"
#include "shaderAccessesReadback.h"
#include "stateObjectTracker.h"

#include <memory>
#include <optional>
#include <string>
#include <unordered_map>

namespace gits {
namespace DirectX {

class GraphicsPipelineState;
class ComputePipelineState;
class PipelineBindingState;
struct ExecuteIndirectCommandSignature;

// Makes the commands dumped by the pipeline state dump layer run with instrumented shaders, which
// record the descriptors they access into the dumped states. Tracks the objects set on command
// lists, as the pipeline of a command list is replaced for an instrumented command and set back
// after it. Does nothing if shader instrumentation is disabled.
class PipelineStateInstrumentationService {
public:
  template <typename Desc>
  using PipelineStateDescs = std::unordered_map<ObjectKey, std::unique_ptr<Desc>>;

  // The root signatures, the pipeline state descriptions and the state objects are the ones
  // tracked by the pipeline state dump layer
  PipelineStateInstrumentationService(
      bool enabled,
      const std::unordered_map<ObjectKey, D3D12_ROOT_SIGNATURE_DESC2*>& rootSignatureDescs,
      const PipelineStateDescs<D3D12_GRAPHICS_PIPELINE_STATE_DESC_Argument>&
          graphicsPipelineStateDescs,
      const PipelineStateDescs<D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument>&
          computePipelineStateDescs,
      const PipelineStateDescs<D3D12_PIPELINE_STATE_STREAM_DESC_Argument>& pipelineStateDescs,
      const StateObjectTracker& stateObjectTracker,
      ShaderAccessesReadback& readback);
  ~PipelineStateInstrumentationService();
  PipelineStateInstrumentationService(const PipelineStateInstrumentationService&) = delete;
  PipelineStateInstrumentationService& operator=(const PipelineStateInstrumentationService&) =
      delete;

  // Have to be called before the device is created, as shader instrumentation can't be enabled
  // once a device exists
  void CreateDevice(D3D12CreateDeviceCommand& c);
  void CreateDevice(ID3D12DeviceFactoryCreateDeviceCommand& c);
  void CreateRootSignature(ID3D12DeviceCreateRootSignatureCommand& c);
  void CreateDescriptorHeap(ID3D12DeviceCreateDescriptorHeapCommand& c);
  // Has to be called before the state object tracker forgets the interface
  void DestroyInterface(ObjectKey key);

  void CreateCommandList(ID3D12DeviceCreateCommandListCommand& c);
  void Reset(ID3D12GraphicsCommandListResetCommand& c);
  void ClearState(ID3D12GraphicsCommandListClearStateCommand& c);
  void SetPipelineState(ID3D12GraphicsCommandListSetPipelineStateCommand& c);
  void SetPipelineState1(ID3D12GraphicsCommandList4SetPipelineState1Command& c);
  void SetDescriptorHeaps(ID3D12GraphicsCommandListSetDescriptorHeapsCommand& c);
  void SetGraphicsRootSignature(ID3D12GraphicsCommandListSetGraphicsRootSignatureCommand& c);
  void SetComputeRootSignature(ID3D12GraphicsCommandListSetComputeRootSignatureCommand& c);

  // Makes the draw or the dispatch recorded next run with instrumented shaders
  // computeState - compute state of the command list, set back after a graphics command as its
  // accesses are packed by a compute shader
  void BeginDraw(ID3D12GraphicsCommandList* commandList,
                 ObjectKey commandListKey,
                 const GraphicsPipelineState& state,
                 const ComputePipelineState& computeState);
  void BeginDispatch(ID3D12GraphicsCommandList* commandList,
                     ObjectKey commandListKey,
                     const ComputePipelineState& state);

  // Make a DispatchRays or an ExecuteIndirect run with instrumented shaders once the layers
  // handled after the pipeline state dump layer patch its buffers for the replay, which they set
  // their own pipeline to do. The shaders are instrumented by BeginDispatchRays or
  // BeginExecuteIndirect, which set the accesses to the dumped state.
  // streamDesc - DispatchRays arguments of the command as they are in the stream
  // computeState - compute state of the command list, as for a draw
  void DeferDispatchRays(ID3D12GraphicsCommandList* commandList,
                         ObjectKey commandListKey,
                         CommandKey key,
                         ComputePipelineState& state,
                         const D3D12_DISPATCH_RAYS_DESC& streamDesc);
  void DeferExecuteIndirect(ID3D12GraphicsCommandList* commandList,
                            ObjectKey commandListKey,
                            CommandKey key,
                            const ExecuteIndirectCommandSignature& commandSignature,
                            GraphicsPipelineState& state,
                            const ComputePipelineState& computeState);
  void DeferExecuteIndirect(ID3D12GraphicsCommandList* commandList,
                            ObjectKey commandListKey,
                            CommandKey key,
                            const ExecuteIndirectCommandSignature& commandSignature,
                            ComputePipelineState& state);
  // streamDesc - null if the DispatchRays arguments of the command are not known, the shaders
  // are not instrumented then
  void DeferExecuteIndirectDispatchRays(ID3D12GraphicsCommandList* commandList,
                                        ObjectKey commandListKey,
                                        CommandKey key,
                                        const ExecuteIndirectCommandSignature& commandSignature,
                                        ComputePipelineState& state,
                                        const D3D12_DISPATCH_RAYS_DESC* streamDesc);

  // Makes a deferred DispatchRays run with instrumented shaders. Has to be called once the shader
  // tables of the command are replaced by the copies patched for the replay.
  void BeginDispatchRays(ID3D12GraphicsCommandList4DispatchRaysCommand& c);
  // Does the same for a deferred ExecuteIndirect, once its argument buffer is replaced by the
  // copy patched for the replay. The command signature of the command is replaced for the call if
  // it sets root arguments.
  // desc - DispatchRays arguments of the command with the shader tables replaced by the copies
  // patched for the replay, null if there are none
  void BeginExecuteIndirect(ID3D12GraphicsCommandListExecuteIndirectCommand& c,
                            const D3D12_DISPATCH_RAYS_DESC* desc);

  // Sets the pipeline of the command list back after the command recorded with instrumented
  // shaders. Returns the accesses of the command, empty if it is not instrumented.
  std::shared_ptr<ShaderAccesses> End(ID3D12GraphicsCommandList* commandList,
                                      ObjectKey commandListKey);
  // Does the same for ExecuteIndirect and sets its command signature back
  // bindings - root arguments to set back, as the command changes them
  void EndExecuteIndirect(ID3D12GraphicsCommandListExecuteIndirectCommand& c,
                          const PipelineBindingState* bindings);

private:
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

  // A DispatchRays or an ExecuteIndirect waiting for its buffers to be patched for the replay
  struct PendingCommand {
    CommandKey Key{};
    // The state dumped for the command, one of them is set
    GraphicsPipelineState* GraphicsState{};
    ComputePipelineState* ComputeState{};
    // Compute root arguments of the command list, set along with the graphics state
    const PipelineBindingState* ComputeBindings{};
    // Set for ExecuteIndirect
    const ExecuteIndirectCommandSignature* CommandSignature{};
    // DispatchRays arguments of the command as they are in the stream, set if it dispatches rays
    std::optional<D3D12_DISPATCH_RAYS_DESC> StreamDesc;
  };

  void SetInitialPipelineState(ObjectKey commandListKey,
                               ObjectKey pipelineStateKey,
                               ID3D12PipelineState* pipelineState);
  // Returns the accesses of the command, which hold the reason if it is not instrumented
  // computeBindings - compute root arguments of the command list, set for a graphics command
  // commandSignature - set for ExecuteIndirect
  template <typename State>
  std::shared_ptr<ShaderAccesses> BeginCommand(
      ID3D12GraphicsCommandList* commandList,
      ObjectKey commandListKey,
      const State& state,
      const PipelineBindingState* computeBindings,
      const ExecuteIndirectCommandSignature* commandSignature = nullptr);
  // desc - DispatchRays arguments of the pending command as they are replayed, if it dispatches
  // rays
  void BeginPending(ID3D12GraphicsCommandList* commandList,
                    ObjectKey commandListKey,
                    CommandKey key,
                    bool skip,
                    const char* commandName,
                    const D3D12_DISPATCH_RAYS_DESC* desc);
  // bindings - root arguments to set back if the command changes them
  std::shared_ptr<ShaderAccesses> EndCommand(ID3D12GraphicsCommandList* commandList,
                                             ObjectKey commandListKey,
                                             const PipelineBindingState* bindings);
  // Logs and returns the reason the shaders of a command are not instrumented
  std::shared_ptr<ShaderAccesses> GetNotInstrumented(const char* commandName,
                                                     CommandKey key,
                                                     const std::string& error) const;

private:
  const std::unordered_map<ObjectKey, D3D12_ROOT_SIGNATURE_DESC2*>& m_RootSignatureDescs;
  const PipelineStateDescs<D3D12_GRAPHICS_PIPELINE_STATE_DESC_Argument>&
      m_GraphicsPipelineStateDescs;
  const PipelineStateDescs<D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument>& m_ComputePipelineStateDescs;
  const PipelineStateDescs<D3D12_PIPELINE_STATE_STREAM_DESC_Argument>& m_PipelineStateDescs;
  const StateObjectTracker& m_StateObjectTracker;
  ShaderAccessesReadback& m_Readback;

  std::unordered_map<ObjectKey, D3D12_DESCRIPTOR_HEAP_DESC> m_DescriptorHeaps;
  // Empty if shader instrumentation is disabled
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
