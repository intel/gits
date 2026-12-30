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
#include "pipelineBindingState.h"
#include "pipelineStateExecuteIndirectDump.h"
#include "pipelineStateDispatchRaysDump.h"
#include "stateObjectTracker.h"
#include "descriptorHeapTracker.h"
#include "descriptorRootSignatureService.h"
#include "shaderReflection.h"

#include <filesystem>
#include <fstream>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gits {
namespace DirectX {

class ComputePipelineState {
public:
  ComputePipelineState(DescriptorHeapTracker& descriptorService, bool dumpOnlyUsedBindings);
  void Reset();
  void SetStateDesc(ObjectKey pipelineStateKey,
                    const D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument* stateDesc) {
    m_PipelineStateKey = pipelineStateKey;
    m_StateDesc = stateDesc;
    m_IntelStateDesc = nullptr;
    m_StateStreamDesc = nullptr;
    m_ShaderBindingsValid = false;
  }
  // Pipeline state created with Intel extensions
  void SetStateDesc(ObjectKey pipelineStateKey,
                    const PointerArgument<INTC_D3D12_COMPUTE_PIPELINE_STATE_DESC>* stateDesc) {
    m_PipelineStateKey = pipelineStateKey;
    m_IntelStateDesc = stateDesc;
    m_StateDesc = nullptr;
    m_StateStreamDesc = nullptr;
    m_ShaderBindingsValid = false;
  }
  void SetStateDesc(ObjectKey pipelineStateKey,
                    const D3D12_PIPELINE_STATE_STREAM_DESC_Argument* stateDesc) {
    m_PipelineStateKey = pipelineStateKey;
    m_StateStreamDesc = stateDesc;
    m_StateDesc = nullptr;
    m_IntelStateDesc = nullptr;
    m_ShaderBindingsValid = false;
  }
  // Sets a pipeline state whose description is not known
  void ClearStateDesc(ObjectKey pipelineStateKey) {
    m_PipelineStateKey = pipelineStateKey;
    m_StateDesc = nullptr;
    m_IntelStateDesc = nullptr;
    m_StateStreamDesc = nullptr;
    m_ShaderBindings.Reset();
    m_ShaderBindingsValid = false;
    m_ShaderBindingsFailed = false;
  }
  void Dispatch(ID3D12GraphicsCommandListDispatchCommand& c);
  void ExecuteIndirect(const ExecuteIndirectState& executeIndirect) {
    m_ExecuteIndirect = executeIndirect;
  }
  // Resets what the arguments of ExecuteIndirect set, as the command does once it is done
  void ResetIndirectArguments(const D3D12_COMMAND_SIGNATURE_DESC& commandSignature) {
    m_BindingState.ResetIndirectArguments(commandSignature);
  }
  // stateObject is empty if the state object is not tracked
  void SetStateObject(ObjectKey stateObjectKey,
                      std::shared_ptr<const StateObjectTracker::StateObject> stateObject) {
    m_StateObjectKey = stateObjectKey;
    m_StateObject = std::move(stateObject);
    m_StateObjectBindingsValid = false;
  }
  // Set also for ExecuteIndirect that dispatches rays
  void DispatchRays(const DispatchRaysState& dispatchRays) {
    m_DispatchRays = dispatchRays;
  }
  // Descriptors accessed by the shader of the command the state is dumped for
  void SetShaderAccesses(std::shared_ptr<ShaderAccesses> accesses) {
    m_ShaderAccesses = std::move(accesses);
  }
  ObjectKey GetRootSignatureKey() const {
    return m_RootSignatureKey;
  }
  const D3D12_ROOT_SIGNATURE_DESC2* GetRootSignatureDesc() const {
    return m_RootSignatureDesc;
  }
  const PipelineBindingState& GetBindingState() const {
    return m_BindingState;
  }
  // Empty if the state object is not tracked
  std::shared_ptr<const StateObjectTracker::StateObject> GetStateObject() const {
    return m_StateObject;
  }
  void DumpState(const std::wstring& dumpDir);
  void SetRootSignature(ObjectKey rootSignatureKey, D3D12_ROOT_SIGNATURE_DESC2* desc);
  void SetComputeRoot32BitConstant(ID3D12GraphicsCommandListSetComputeRoot32BitConstantCommand& c);
  void SetComputeRoot32BitConstants(
      ID3D12GraphicsCommandListSetComputeRoot32BitConstantsCommand& c);
  void SetComputeRootConstantBufferView(
      ID3D12GraphicsCommandListSetComputeRootConstantBufferViewCommand& c);
  void SetComputeRootUnorderedAccessView(
      ID3D12GraphicsCommandListSetComputeRootUnorderedAccessViewCommand& c);
  void SetComputeRootShaderResourceView(
      ID3D12GraphicsCommandListSetComputeRootShaderResourceViewCommand& c);
  void SetComputeRootDescriptorTable(
      ID3D12GraphicsCommandListSetComputeRootDescriptorTableCommand& c);

  CommandKey GetDispatchKey() const {
    return m_Dispatch.has_value() ? m_Dispatch->Key : 0;
  }
  std::vector<UavView> GetUAVs();

private:
  void DumpState(std::ofstream& stream);
  void DumpStateDesc(std::ofstream& stream);
  void DumpIntelStateDesc(std::ofstream& stream);
  void DumpRootSignature(std::ofstream& stream);
  void DumpDispatchRaysState(std::ofstream& stream);
  const PipelineShaderBindings* GetShaderBindings();
  const PipelineShaderBindings* GetStateObjectBindings();
  // Null if the state is not dumped for ExecuteIndirect
  const D3D12_COMMAND_SIGNATURE_DESC* GetCommandSignatureDesc() const {
    return m_ExecuteIndirect.has_value() ? m_ExecuteIndirect->CommandSignature->Desc->Value
                                         : nullptr;
  }

private:
  PipelineBindingState m_BindingState;
  PipelineShaderBindings m_ShaderBindings;
  bool m_DumpOnlyUsedBindings{};
  bool m_ShaderBindingsValid{};
  bool m_ShaderBindingsFailed{};
  ObjectKey m_PipelineStateKey{};
  const D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument* m_StateDesc{};
  const PointerArgument<INTC_D3D12_COMPUTE_PIPELINE_STATE_DESC>* m_IntelStateDesc{};
  const D3D12_PIPELINE_STATE_STREAM_DESC_Argument* m_StateStreamDesc{};
  ObjectKey m_RootSignatureKey{};
  D3D12_ROOT_SIGNATURE_DESC2* m_RootSignatureDesc{};

  struct DispatchCommand {
    CommandKey Key{};
    UINT ThreadGroupCountX{};
    UINT ThreadGroupCountY{};
    UINT ThreadGroupCountZ{};
  };
  std::optional<DispatchCommand> m_Dispatch;
  std::optional<ExecuteIndirectState> m_ExecuteIndirect;
  std::shared_ptr<ShaderAccesses> m_ShaderAccesses;

  // Raytracing uses the compute root signature and a state object instead of a pipeline state.
  ObjectKey m_StateObjectKey{};
  std::shared_ptr<const StateObjectTracker::StateObject> m_StateObject;
  PipelineShaderBindings m_StateObjectBindings;
  bool m_StateObjectBindingsValid{};
  bool m_StateObjectBindingsAvailable{};
  std::optional<DispatchRaysState> m_DispatchRays;
};

} // namespace DirectX
} // namespace gits
