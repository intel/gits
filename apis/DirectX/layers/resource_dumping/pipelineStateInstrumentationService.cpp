// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "pipelineStateInstrumentationService.h"
#include "graphicsPipelineState.h"
#include "computePipelineState.h"
#include "pipelineStateExecuteIndirectDump.h"
#include "keyUtils.h"
#include "log.h"
#include "to_string/toStr.h"

namespace gits {
namespace DirectX {

PipelineStateInstrumentationService::PipelineStateInstrumentationService(
    bool enabled,
    const std::unordered_map<ObjectKey, D3D12_ROOT_SIGNATURE_DESC2*>& rootSignatureDescs,
    const PipelineStateDescs<D3D12_GRAPHICS_PIPELINE_STATE_DESC_Argument>&
        graphicsPipelineStateDescs,
    const PipelineStateDescs<D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument>& computePipelineStateDescs,
    const PipelineStateDescs<D3D12_PIPELINE_STATE_STREAM_DESC_Argument>& pipelineStateDescs,
    const StateObjectTracker& stateObjectTracker,
    ShaderAccessesReadback& readback)
    : m_RootSignatureDescs(rootSignatureDescs),
      m_GraphicsPipelineStateDescs(graphicsPipelineStateDescs),
      m_ComputePipelineStateDescs(computePipelineStateDescs),
      m_PipelineStateDescs(pipelineStateDescs),
      m_StateObjectTracker(stateObjectTracker),
      m_Readback(readback) {
  if (enabled) {
    m_Instrumentation =
        std::make_unique<PipelineStateInstrumentation>(m_DescriptorHeaps, m_RootSignatureDescs);
  }
}

PipelineStateInstrumentationService::~PipelineStateInstrumentationService() = default;

void PipelineStateInstrumentationService::CreateDevice(D3D12CreateDeviceCommand& c) {
  if (m_Instrumentation) {
    m_Instrumentation->EnableShaderInstrumentation();
  }
}

void PipelineStateInstrumentationService::CreateDevice(ID3D12DeviceFactoryCreateDeviceCommand& c) {
  if (m_Instrumentation && c.m_Object.Value) {
    m_Instrumentation->EnableShaderInstrumentation(c.m_Object.Value);
  }
}

void PipelineStateInstrumentationService::CreateRootSignature(
    ID3D12DeviceCreateRootSignatureCommand& c) {
  if (m_Instrumentation && !c.Skip && c.m_Result.Value == S_OK && c.m_ppvRootSignature.Value &&
      *c.m_ppvRootSignature.Value) {
    m_Instrumentation->AddRootSignature(
        c.m_ppvRootSignature.Key, static_cast<ID3D12RootSignature*>(*c.m_ppvRootSignature.Value));
  }
}

void PipelineStateInstrumentationService::CreateDescriptorHeap(
    ID3D12DeviceCreateDescriptorHeapCommand& c) {
  if (m_Instrumentation) {
    m_DescriptorHeaps[c.m_ppvHeap.Key] = *c.m_pDescriptorHeapDesc.Value;
  }
}

void PipelineStateInstrumentationService::DestroyInterface(ObjectKey key) {
  if (!m_Instrumentation) {
    return;
  }
  if (auto stateObject = m_StateObjectTracker.GetStateObject(key)) {
    m_Instrumentation->DestroyStateObject(stateObject->Key);
  }
  m_Instrumentation->ResetCommandList(key);
  m_CommandListObjects.erase(key);
  m_InstrumentedCommands.erase(key);
  m_PendingCommands.erase(key);
  m_StreamCommandSignatures.erase(key);
}

void PipelineStateInstrumentationService::CreateCommandList(
    ID3D12DeviceCreateCommandListCommand& c) {
  if (m_Instrumentation) {
    SetInitialPipelineState(c.m_ppCommandList.Key, c.m_pInitialState.Key, c.m_pInitialState.Value);
  }
}

void PipelineStateInstrumentationService::Reset(ID3D12GraphicsCommandListResetCommand& c) {
  if (!m_Instrumentation) {
    return;
  }
  m_InstrumentedCommands.erase(c.m_Object.Key);
  m_PendingCommands.erase(c.m_Object.Key);
  m_StreamCommandSignatures.erase(c.m_Object.Key);
  m_Instrumentation->ResetCommandList(c.m_Object.Key);
  SetInitialPipelineState(c.m_Object.Key, c.m_pInitialState.Key, c.m_pInitialState.Value);
}

// The pipeline state, root signatures and descriptor heaps set so far are lost. Instrumented
// commands rely on the tracked ones, as they set them again.
void PipelineStateInstrumentationService::ClearState(
    ID3D12GraphicsCommandListClearStateCommand& c) {
  if (m_Instrumentation) {
    SetInitialPipelineState(c.m_Object.Key, c.m_pPipelineState.Key, c.m_pPipelineState.Value);
  }
}

void PipelineStateInstrumentationService::SetInitialPipelineState(
    ObjectKey commandListKey, ObjectKey pipelineStateKey, ID3D12PipelineState* pipelineState) {
  CommandListObjects& objects = m_CommandListObjects[commandListKey];
  objects = CommandListObjects{};
  objects.PipelineStateKey = pipelineStateKey;
  objects.PipelineState = pipelineState;
}

void PipelineStateInstrumentationService::SetPipelineState(
    ID3D12GraphicsCommandListSetPipelineStateCommand& c) {
  if (!m_Instrumentation) {
    return;
  }
  CommandListObjects& objects = m_CommandListObjects[c.m_Object.Key];
  objects.PipelineStateKey = c.m_pPipelineState.Key;
  objects.PipelineState = c.m_pPipelineState.Value;
  objects.StateObject = nullptr;
}

void PipelineStateInstrumentationService::SetPipelineState1(
    ID3D12GraphicsCommandList4SetPipelineState1Command& c) {
  if (!m_Instrumentation) {
    return;
  }
  // A state object replaces the pipeline state
  CommandListObjects& objects = m_CommandListObjects[c.m_Object.Key];
  objects.PipelineStateKey = ObjectKey{};
  objects.PipelineState = nullptr;
  objects.StateObject = c.m_pStateObject.Value;
}

void PipelineStateInstrumentationService::SetDescriptorHeaps(
    ID3D12GraphicsCommandListSetDescriptorHeapsCommand& c) {
  if (!m_Instrumentation) {
    return;
  }
  // All the previously set heaps are unset
  CommandListObjects& objects = m_CommandListObjects[c.m_Object.Key];
  objects.ResourceHeapKey = ObjectKey{};
  objects.SamplerHeapKey = ObjectKey{};
  for (ObjectKey heapKey : c.m_ppDescriptorHeaps.Keys) {
    auto it = m_DescriptorHeaps.find(heapKey);
    if (it == m_DescriptorHeaps.end()) {
      continue;
    }
    if (it->second.Type == D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV) {
      objects.ResourceHeapKey = heapKey;
    } else if (it->second.Type == D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER) {
      objects.SamplerHeapKey = heapKey;
    }
  }
}

void PipelineStateInstrumentationService::SetGraphicsRootSignature(
    ID3D12GraphicsCommandListSetGraphicsRootSignatureCommand& c) {
  if (m_Instrumentation) {
    m_CommandListObjects[c.m_Object.Key].GraphicsRootSignature = c.m_pRootSignature.Value;
  }
}

void PipelineStateInstrumentationService::SetComputeRootSignature(
    ID3D12GraphicsCommandListSetComputeRootSignatureCommand& c) {
  if (m_Instrumentation) {
    m_CommandListObjects[c.m_Object.Key].ComputeRootSignature = c.m_pRootSignature.Value;
  }
}

void PipelineStateInstrumentationService::BeginDraw(ID3D12GraphicsCommandList* commandList,
                                                    ObjectKey commandListKey,
                                                    const GraphicsPipelineState& state,
                                                    const ComputePipelineState& computeState) {
  if (m_Instrumentation && commandList) {
    BeginCommand(commandList, commandListKey, state, &computeState.GetBindingState());
  }
}

void PipelineStateInstrumentationService::BeginDispatch(ID3D12GraphicsCommandList* commandList,
                                                        ObjectKey commandListKey,
                                                        const ComputePipelineState& state) {
  if (m_Instrumentation && commandList) {
    BeginCommand(commandList, commandListKey, state, nullptr);
  }
}

template <typename State>
std::shared_ptr<ShaderAccesses> PipelineStateInstrumentationService::BeginCommand(
    ID3D12GraphicsCommandList* commandList,
    ObjectKey commandListKey,
    const State& state,
    const PipelineBindingState* computeBindings,
    const ExecuteIndirectCommandSignature* commandSignature) {
  const CommandListObjects& objects = m_CommandListObjects[commandListKey];
  const bool compute = !computeBindings;

  PipelineStateInstrumentation::Pipeline pipeline{};
  pipeline.Compute = compute;
  pipeline.PipelineStateKey = objects.PipelineStateKey;
  pipeline.PipelineState = objects.PipelineState;
  if (compute) {
    auto it = m_ComputePipelineStateDescs.find(objects.PipelineStateKey);
    if (it != m_ComputePipelineStateDescs.end()) {
      pipeline.ComputeDesc = it->second->Value;
    }
  } else {
    auto it = m_GraphicsPipelineStateDescs.find(objects.PipelineStateKey);
    if (it != m_GraphicsPipelineStateDescs.end()) {
      pipeline.GraphicsDesc = it->second->Value;
    }
  }
  if (!pipeline.ComputeDesc && !pipeline.GraphicsDesc) {
    auto it = m_PipelineStateDescs.find(objects.PipelineStateKey);
    if (it != m_PipelineStateDescs.end()) {
      pipeline.StreamDesc = it->second->Value;
    }
  }
  pipeline.RootSignatureKey = state.GetRootSignatureKey();
  pipeline.RootSignature = compute ? objects.ComputeRootSignature : objects.GraphicsRootSignature;
  pipeline.RootSignatureDesc = state.GetRootSignatureDesc();
  pipeline.Bindings = &state.GetBindingState();
  if (!compute) {
    pipeline.ComputeRootSignature = objects.ComputeRootSignature;
    pipeline.ComputeBindings = computeBindings;
  }
  pipeline.ResourceHeapKey = objects.ResourceHeapKey;
  pipeline.SamplerHeapKey = objects.SamplerHeapKey;
  if (commandSignature) {
    pipeline.CommandSignatureKey = commandSignature->Key;
    pipeline.CommandSignatureDesc = commandSignature->Desc->Value;
  }

  PipelineStateInstrumentation::Command command =
      m_Instrumentation->Begin(commandList, commandListKey, pipeline);
  if (!command.Accesses->Error.empty()) {
    LOG_WARNING << "PipelineStateDump: shaders of a command on command list O"
                << keyToStr(commandListKey) << " not instrumented - " << command.Accesses->Error;
  }
  std::shared_ptr<ShaderAccesses> accesses = command.Accesses;
  m_InstrumentedCommands[commandListKey] = std::move(command);
  return accesses;
}

void PipelineStateInstrumentationService::DeferDispatchRays(
    ID3D12GraphicsCommandList* commandList,
    ObjectKey commandListKey,
    CommandKey key,
    ComputePipelineState& state,
    const D3D12_DISPATCH_RAYS_DESC& streamDesc) {
  if (!m_Instrumentation || !commandList) {
    return;
  }
  PendingCommand pending{};
  pending.Key = key;
  pending.ComputeState = &state;
  pending.StreamDesc = streamDesc;
  m_PendingCommands[commandListKey] = pending;
}

void PipelineStateInstrumentationService::DeferExecuteIndirect(
    ID3D12GraphicsCommandList* commandList,
    ObjectKey commandListKey,
    CommandKey key,
    const ExecuteIndirectCommandSignature& commandSignature,
    GraphicsPipelineState& state,
    const ComputePipelineState& computeState) {
  if (!m_Instrumentation || !commandList) {
    return;
  }
  PendingCommand pending{};
  pending.Key = key;
  pending.GraphicsState = &state;
  pending.ComputeBindings = &computeState.GetBindingState();
  pending.CommandSignature = &commandSignature;
  m_PendingCommands[commandListKey] = pending;
}

void PipelineStateInstrumentationService::DeferExecuteIndirect(
    ID3D12GraphicsCommandList* commandList,
    ObjectKey commandListKey,
    CommandKey key,
    const ExecuteIndirectCommandSignature& commandSignature,
    ComputePipelineState& state) {
  if (!m_Instrumentation || !commandList) {
    return;
  }
  PendingCommand pending{};
  pending.Key = key;
  pending.ComputeState = &state;
  pending.CommandSignature = &commandSignature;
  m_PendingCommands[commandListKey] = pending;
}

void PipelineStateInstrumentationService::DeferExecuteIndirectDispatchRays(
    ID3D12GraphicsCommandList* commandList,
    ObjectKey commandListKey,
    CommandKey key,
    const ExecuteIndirectCommandSignature& commandSignature,
    ComputePipelineState& state,
    const D3D12_DISPATCH_RAYS_DESC* streamDesc) {
  if (!m_Instrumentation || !commandList) {
    return;
  }
  if (!streamDesc) {
    state.SetShaderAccesses(
        GetNotInstrumented("ExecuteIndirect", key, "shader tables of the command are not known"));
    return;
  }
  PendingCommand pending{};
  pending.Key = key;
  pending.ComputeState = &state;
  pending.CommandSignature = &commandSignature;
  pending.StreamDesc = *streamDesc;
  m_PendingCommands[commandListKey] = pending;
}

void PipelineStateInstrumentationService::BeginDispatchRays(
    ID3D12GraphicsCommandList4DispatchRaysCommand& c) {
  BeginPending(c.m_Object.Value, c.m_Object.Key, c.Key, c.Skip, "DispatchRays", c.m_pDesc.Value);
}

void PipelineStateInstrumentationService::BeginExecuteIndirect(
    ID3D12GraphicsCommandListExecuteIndirectCommand& c, const D3D12_DISPATCH_RAYS_DESC* desc) {
  BeginPending(c.m_Object.Value, c.m_Object.Key, c.Key, c.Skip, "ExecuteIndirect", desc);

  // A command signature that sets root arguments is tied to a root signature, so the command is
  // called with the one created for the root signature of instrumented shaders.
  auto it = m_InstrumentedCommands.find(c.m_Object.Key);
  if (it != m_InstrumentedCommands.end() && it->second.CommandSignature) {
    m_StreamCommandSignatures[c.m_Object.Key] = c.m_pCommandSignature.Value;
    c.m_pCommandSignature.Value = it->second.CommandSignature.Get();
  }
}

void PipelineStateInstrumentationService::BeginPending(ID3D12GraphicsCommandList* commandList,
                                                       ObjectKey commandListKey,
                                                       CommandKey key,
                                                       bool skip,
                                                       const char* commandName,
                                                       const D3D12_DISPATCH_RAYS_DESC* desc) {
  auto it = m_PendingCommands.find(commandListKey);
  if (it == m_PendingCommands.end() || it->second.Key != key) {
    return;
  }
  const PendingCommand pending = it->second;
  m_PendingCommands.erase(it);
  if (!m_Instrumentation || skip || !commandList) {
    return;
  }
  if (pending.GraphicsState) {
    pending.GraphicsState->SetShaderAccesses(
        BeginCommand(commandList, commandListKey, *pending.GraphicsState, pending.ComputeBindings,
                     pending.CommandSignature));
    return;
  }
  ComputePipelineState* state = pending.ComputeState;
  if (!pending.StreamDesc) {
    state->SetShaderAccesses(
        BeginCommand(commandList, commandListKey, *state, nullptr, pending.CommandSignature));
    return;
  }
  if (!desc) {
    state->SetShaderAccesses(GetNotInstrumented(
        commandName, key,
        "shader tables of the command are not replaced by copies patched for the replay, their "
        "shader identifiers can't be replaced"));
    return;
  }
  const CommandListObjects& objects = m_CommandListObjects[commandListKey];

  PipelineStateInstrumentation::Pipeline pipeline{};
  pipeline.Compute = true;
  pipeline.TrackedStateObject = state->GetStateObject();
  pipeline.StateObject = objects.StateObject;
  pipeline.RootSignatureKey = state->GetRootSignatureKey();
  pipeline.RootSignature = objects.ComputeRootSignature;
  pipeline.RootSignatureDesc = state->GetRootSignatureDesc();
  pipeline.Bindings = &state->GetBindingState();
  pipeline.ResourceHeapKey = objects.ResourceHeapKey;
  pipeline.SamplerHeapKey = objects.SamplerHeapKey;
  if (pending.CommandSignature) {
    pipeline.CommandSignatureKey = pending.CommandSignature->Key;
    pipeline.CommandSignatureDesc = pending.CommandSignature->Desc->Value;
  }

  PipelineStateInstrumentation::Command command = m_Instrumentation->BeginDispatchRays(
      commandList, commandListKey, pipeline, *desc, *pending.StreamDesc,
      m_StateObjectTracker.GetExportNames());
  if (!command.Accesses->Error.empty()) {
    LOG_WARNING << "PipelineStateDump: shaders of " << commandName << " call " << keyToStr(key)
                << " not instrumented - " << command.Accesses->Error;
  }
  state->SetShaderAccesses(command.Accesses);
  m_InstrumentedCommands[commandListKey] = std::move(command);
}

std::shared_ptr<ShaderAccesses> PipelineStateInstrumentationService::End(
    ID3D12GraphicsCommandList* commandList, ObjectKey commandListKey) {
  return EndCommand(commandList, commandListKey, nullptr);
}

void PipelineStateInstrumentationService::EndExecuteIndirect(
    ID3D12GraphicsCommandListExecuteIndirectCommand& c, const PipelineBindingState* bindings) {
  auto it = m_StreamCommandSignatures.find(c.m_Object.Key);
  if (it != m_StreamCommandSignatures.end()) {
    c.m_pCommandSignature.Value = it->second;
    m_StreamCommandSignatures.erase(it);
  }
  EndCommand(c.m_Object.Value, c.m_Object.Key, bindings);
}

std::shared_ptr<ShaderAccesses> PipelineStateInstrumentationService::EndCommand(
    ID3D12GraphicsCommandList* commandList,
    ObjectKey commandListKey,
    const PipelineBindingState* bindings) {
  // A pending command not begun by now is not instrumented
  m_PendingCommands.erase(commandListKey);
  auto it = m_InstrumentedCommands.find(commandListKey);
  if (it == m_InstrumentedCommands.end()) {
    return {};
  }
  std::shared_ptr<ShaderAccesses> accesses = it->second.Accesses;
  if (commandList) {
    m_Instrumentation->End(commandList, it->second, m_Readback, bindings);
  }
  m_InstrumentedCommands.erase(it);
  return accesses;
}

std::shared_ptr<ShaderAccesses> PipelineStateInstrumentationService::GetNotInstrumented(
    const char* commandName, CommandKey key, const std::string& error) const {
  auto accesses = std::make_shared<ShaderAccesses>();
  accesses->Error = error;
  LOG_WARNING << "PipelineStateDump: shaders of " << commandName << " call " << keyToStr(key)
              << " not instrumented - " << accesses->Error;
  return accesses;
}

} // namespace DirectX
} // namespace gits
