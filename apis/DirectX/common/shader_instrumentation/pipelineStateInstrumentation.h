// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "rootArguments.h"
#include "shaderAccessInstrumentation.h"
#include "shaderAccessPacking.h"
#include "shaderAccessesReadback.h"
#include "stateObjectInstrumentation.h"
#include "stateObjectTracker.h"

#include <d3d12.h>
#include <wrl/client.h>
#include <array>
#include <atomic>
#include <map>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gits {
namespace DirectX {

// Makes draws, dispatches, DispatchRays and ExecuteIndirect run with instrumented shaders, which
// record the descriptors they access into a buffer. The pipeline state or the state object and
// the root signature of the command are replaced only for the command, with ones created for the
// instrumented shaders. So is the command signature of ExecuteIndirect if it sets root
// arguments, as it is tied to the root signature.
// The commands of a command list record into one buffer, which is packed, read back and cleared
// after each of them. Its packed content is kept in memory until the commands are dumped, so
// commands are instrumented only as long as it fits a memory budget.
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
    const RootArguments* Bindings{};
    // Compute root signature and root arguments of the command list, set for a graphics
    // command. They are set back after it, as what it records is packed by a compute shader.
    ID3D12RootSignature* ComputeRootSignature{};
    const RootArguments* ComputeBindings{};
    // Descriptor heaps set on the command list
    ObjectKey ResourceHeapKey{};
    ObjectKey SamplerHeapKey{};
    // Command signature of ExecuteIndirect, not set for the other commands
    ObjectKey CommandSignatureKey{};
    const D3D12_COMMAND_SIGNATURE_DESC* CommandSignatureDesc{};
  };

  // A command being recorded with instrumented shaders
  struct Command {
    // Holds the reason if the command is not instrumented
    std::shared_ptr<ShaderAccesses> Accesses;
    Pipeline State;
    // Set if the pipeline of the command list is replaced
    Microsoft::WRL::ComPtr<ID3D12Resource> Buffer;
    // The buffer what the command records is packed into
    Microsoft::WRL::ComPtr<ID3D12Resource> PackedBuffer;
    // Set if ExecuteIndirect has to be called with this command signature instead of the one of
    // the stream
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> CommandSignature;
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
  // Has to be called when a command list is reset or destroyed, as the commands recorded next
  // can't record into the buffer of the ones recorded so far
  void ResetCommandList(ObjectKey commandListKey);
  // Makes the command recorded next into the command list run with instrumented shaders
  Command Begin(ID3D12GraphicsCommandList* commandList,
                ObjectKey commandListKey,
                const Pipeline& pipeline);
  // Does the same for DispatchRays. Has to be called once the shader tables of the command are
  // replaced by the copies patched for the replay, as the shader identifiers in them are
  // replaced.
  // desc - the command as it is replayed
  // streamDesc - the command as it is in the stream
  // exportNames - names of the exports the shader tables can refer to
  Command BeginDispatchRays(ID3D12GraphicsCommandList* commandList,
                            ObjectKey commandListKey,
                            const Pipeline& pipeline,
                            const D3D12_DISPATCH_RAYS_DESC& desc,
                            const D3D12_DISPATCH_RAYS_DESC& streamDesc,
                            const std::vector<std::wstring>& exportNames);
  // Packs the recorded accesses, sets the pipeline of the command list back and stages the
  // readback of the packed accesses
  // bindings - root arguments to set back if the command changes them, the ones it is recorded
  // with otherwise
  void End(ID3D12GraphicsCommandList* commandList,
           Command& command,
           ShaderAccessesReadback& readback,
           const RootArguments* bindings = nullptr);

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
  struct CommandSignature {
    // Empty if the command signature can't be created
    Microsoft::WRL::ComPtr<ID3D12CommandSignature> Object;
    std::string Error;
  };
  struct CommandListBuffer {
    Microsoft::WRL::ComPtr<ID3D12Resource> Object;
    UINT64 Size{};
  };
  // The buffer the commands of a command list record into, one after another, and the buffer
  // what a command records is packed into
  struct CommandListBuffers {
    CommandListBuffer Accesses;
    CommandListBuffer PackedAccesses;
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
  // Gets the command signature ExecuteIndirect has to be called with once the root signature is
  // replaced, empty if it is the one of the stream. Returns false with the error set if it can't
  // be created.
  bool GetCommandSignature(ID3D12Device* device,
                           const Pipeline& pipeline,
                           ID3D12RootSignature* rootSignature,
                           Microsoft::WRL::ComPtr<ID3D12CommandSignature>& commandSignature,
                           std::string& error);
  // Tells if the packed accesses of the command fit the memory budget, sets the error if they
  // do not
  bool FitsMemoryBudget(ShaderAccesses& accesses);
  // Gets the buffers of the command list for the command: the one to record into and the one
  // what it records is packed into. Returns false with the error set if they can't be created.
  bool AcquireBuffers(ID3D12Device* device,
                      ObjectKey commandListKey,
                      ShaderAccesses& accesses,
                      Microsoft::WRL::ComPtr<ID3D12Resource>& buffer,
                      Microsoft::WRL::ComPtr<ID3D12Resource>& packedBuffer);
  // Makes the buffer hold the size, by creating it again if it is smaller. Returns false with
  // the error set if it can't be created.
  bool GrowBuffer(ID3D12Device* device,
                  CommandListBuffer& buffer,
                  UINT64 size,
                  std::string& error) const;
  // Zeroes what a command recorded into the buffer
  void ClearBuffer(ID3D12GraphicsCommandList* commandList,
                   ID3D12Resource* buffer,
                   UINT64 size) const;
  // Returns an empty pointer with the error set if the buffer can't be created
  Microsoft::WRL::ComPtr<ID3D12Resource> CreateBuffer(ID3D12Device* device,
                                                      UINT64 size,
                                                      D3D12_RESOURCE_FLAGS flags,
                                                      D3D12_RESOURCE_STATES state,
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
  // Command signatures created for the root signatures binding the buffer of instrumented
  // shaders, by the keys of the command signature and the root signature they are created from
  std::map<std::pair<ObjectKey, ObjectKey>, CommandSignature> m_CommandSignatures;
  StateObjectInstrumentation m_StateObjects;
  ShaderAccessPacking m_Packing;
  // By command list, for the commands recorded since it is reset
  std::unordered_map<ObjectKey, CommandListBuffers> m_CommandListBuffers;
  // Never written, the buffers are cleared by copying from it
  Microsoft::WRL::ComPtr<ID3D12Resource> m_ZeroBuffer;
  // Size of the packed accesses of the commands not dumped yet. Shared with their accesses,
  // which are released by the readback thread and may outlive the instrumentation.
  std::shared_ptr<std::atomic<UINT64>> m_PendingSize;
  // Limit of the pending size, set with the first command
  UINT64 m_MemoryBudget{};
};

} // namespace DirectX
} // namespace gits
