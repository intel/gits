// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "pipelineBindingState.h"
#include "pipelineStateBufferReadback.h"
#include "shaderAccessInstrumentation.h"
#include "stateObjectInstrumentation.h"
#include "stateObjectTracker.h"

#include <d3d12.h>
#include <wrl/client.h>
#include <array>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace gits {
namespace DirectX {

// Makes draws, dispatches and DispatchRays run with instrumented shaders, which record the
// descriptors they access into a buffer. The pipeline state or the state object and the root
// signature of the command are replaced only for the command, with ones created for the
// instrumented shaders.
class PipelineStateInstrumentation {
public:
  // Pipeline state or state object, root signature and bindings a command is recorded with
  struct Pipeline {
    bool Compute{};
    ObjectKey PipelineStateKey{};
    ID3D12PipelineState* PipelineState{};
    // The description the pipeline state is created with, one of them is set
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC* GraphicsDesc{};
    const D3D12_COMPUTE_PIPELINE_STATE_DESC* ComputeDesc{};
    const D3D12_PIPELINE_STATE_STREAM_DESC* StreamDesc{};
    // Set for DispatchRays instead of the pipeline state
    std::shared_ptr<const StateObjectTracker::StateObject> TrackedStateObject;
    ID3D12StateObject* StateObject{};
    ObjectKey RootSignatureKey{};
    ID3D12RootSignature* RootSignature{};
    const D3D12_ROOT_SIGNATURE_DESC2* RootSignatureDesc{};
    const PipelineBindingState* Bindings{};
    // Descriptor heaps set on the command list
    ObjectKey ResourceHeapKey{};
    ObjectKey SamplerHeapKey{};
  };

  // A command being recorded with instrumented shaders
  struct Command {
    // Holds the reason if the command is not instrumented
    std::shared_ptr<ShaderAccesses> Accesses;
    Pipeline State;
    // Set if the pipeline of the command list is replaced
    Microsoft::WRL::ComPtr<ID3D12Resource> Buffer;
    // Objects the command uses, kept until it is executed
    std::vector<Microsoft::WRL::ComPtr<IUnknown>> KeepAlive;
  };

public:
  // The descriptor heaps and the root signatures are the ones created by the stream
  PipelineStateInstrumentation(
      const std::unordered_map<ObjectKey, D3D12_DESCRIPTOR_HEAP_DESC>& descriptorHeaps,
      const std::unordered_map<ObjectKey, D3D12_ROOT_SIGNATURE_DESC2*>& rootSignatureDescs);
  ~PipelineStateInstrumentation();
  PipelineStateInstrumentation(const PipelineStateInstrumentation&) = delete;
  PipelineStateInstrumentation& operator=(const PipelineStateInstrumentation&) = delete;

  // Lets root signatures bind the buffer of instrumented shaders. Has to be called before the
  // device is created.
  // deviceFactory - set if the device is created by a device factory
  void EnableShaderInstrumentation(ID3D12DeviceFactory* deviceFactory = nullptr);
  // Keeps a root signature created by the stream, state objects with instrumented shaders are
  // created with the local ones
  void AddRootSignature(ObjectKey key, ID3D12RootSignature* rootSignature);
  // Releases the state objects with instrumented shaders created for a state object
  void DestroyStateObject(ObjectKey key);
  // Makes the command recorded next into the command list run with instrumented shaders
  Command Begin(ID3D12GraphicsCommandList* commandList, const Pipeline& pipeline);
  // Does the same for DispatchRays. Has to be called once the shader tables of the command are
  // replaced by the copies patched for the replay, as the shader identifiers in them are
  // replaced.
  // desc - the command as it is replayed
  // streamDesc - the command as it is in the stream
  // exportNames - names of the exports the shader tables can refer to
  Command BeginDispatchRays(ID3D12GraphicsCommandList* commandList,
                            const Pipeline& pipeline,
                            const D3D12_DISPATCH_RAYS_DESC& desc,
                            const D3D12_DISPATCH_RAYS_DESC& streamDesc,
                            const std::vector<std::wstring>& exportNames);
  // Sets the pipeline of the command list back and reads back the recorded accesses
  void End(ID3D12GraphicsCommandList* commandList,
           Command& command,
           PipelineStateBufferReadback& bufferReadback);

private:
  using StageShaders = std::array<D3D12_SHADER_BYTECODE, ShaderAccessStageCount>;
  using InstrumentedShaders =
      std::array<std::shared_ptr<const InstrumentedShader>, ShaderAccessStageCount>;

  struct RootSignature {
    // Empty if the root signature can't be created
    Microsoft::WRL::ComPtr<ID3D12RootSignature> Object;
    unsigned BufferParameterIndex{};
    std::string Error;
  };
  struct PipelineState {
    // Empty if the pipeline state can't be created
    Microsoft::WRL::ComPtr<ID3D12PipelineState> Object;
    std::string Error;
  };

  bool GetStageShaders(const Pipeline& pipeline, StageShaders& shaders, std::string& error) const;
  // Assigns locations in the buffer to the registers and the descriptor heaps shaders can access
  void BuildLayout(const Pipeline& pipeline,
                   const StageShaders& shaders,
                   ShaderAccesses& accesses) const;
  // Does the same for the shaders of a state object. The layout depends only on the root
  // signatures and the sizes of the descriptor heaps, so that a state object with instrumented
  // shaders serves all the commands of the state object.
  void BuildStateObjectLayout(const Pipeline& pipeline, ShaderAccesses& accesses) const;
  // slots - number of the locations assigned to registers
  void AssignHeapRecords(const Pipeline& pipeline, UINT64 slots, ShaderAccesses& accesses) const;
  const RootSignature& GetRootSignature(ID3D12Device* device,
                                        ObjectKey key,
                                        const D3D12_ROOT_SIGNATURE_DESC2& source);
  const PipelineState& GetPipelineState(ID3D12Device* device,
                                        const Pipeline& pipeline,
                                        const InstrumentedShaders& shaders,
                                        const ShaderAccesses& accesses,
                                        ID3D12RootSignature* rootSignature);
  // Returns an empty pointer with the error set if the buffer can't be created
  Microsoft::WRL::ComPtr<ID3D12Resource> CreateBuffer(ID3D12Device* device,
                                                      unsigned size,
                                                      std::string& error) const;
  unsigned GetDescriptorHeapSize(ObjectKey heapKey) const;

private:
  const std::unordered_map<ObjectKey, D3D12_DESCRIPTOR_HEAP_DESC>& m_DescriptorHeaps;
  const std::unordered_map<ObjectKey, D3D12_ROOT_SIGNATURE_DESC2*>& m_RootSignatureDescs;
  bool m_Enabled{};
  // Root signatures binding the buffer of instrumented shaders, by the root signature they are
  // created from
  std::unordered_map<ObjectKey, RootSignature> m_RootSignatures;
  // Root signatures created by the stream
  std::unordered_map<ObjectKey, Microsoft::WRL::ComPtr<ID3D12RootSignature>> m_RootSignatureObjects;
  // By the keys of the pipeline state and the root signature and the configuration of shaders
  std::unordered_map<std::string, PipelineState> m_PipelineStates;
  StateObjectInstrumentation m_StateObjects;
};

} // namespace DirectX
} // namespace gits
