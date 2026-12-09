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
#include "descriptorHeapTracker.h"
#include "descriptorRootSignatureService.h"
#include "shaderReflection.h"

#include <filesystem>
#include <fstream>

namespace gits {
namespace DirectX {

class ComputePipelineState {
public:
  ComputePipelineState(DescriptorHeapTracker& descriptorService, bool dumpOnlyUsedBindings);
  void Reset();
  void SetStateDesc(const D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument* stateDesc) {
    m_StateDesc = stateDesc;
    m_StateStreamDesc = nullptr;
    m_ShaderBindingsValid = false;
  }
  void SetStateDesc(const D3D12_PIPELINE_STATE_STREAM_DESC_Argument* stateDesc) {
    m_StateStreamDesc = stateDesc;
    m_StateDesc = nullptr;
    m_ShaderBindingsValid = false;
  }
  void ClearStateDesc() {
    m_StateDesc = nullptr;
    m_StateStreamDesc = nullptr;
    m_ShaderBindings.Reset();
    m_ShaderBindingsValid = false;
    m_ShaderBindingsFailed = false;
  }
  void Dispatch(ID3D12GraphicsCommandListDispatchCommand& c);
  void ExecuteIndirect(const ExecuteIndirectState& executeIndirect) {
    m_ExecuteIndirect = executeIndirect;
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

  CommandKey GetDispatchKey() {
    return m_Dispatch.has_value() ? m_Dispatch->Key : 0;
  };
  std::vector<UavView> GetUAVs();

private:
  void DumpState(std::ofstream& stream);
  void DumpStateDesc(std::ofstream& stream);
  const PipelineShaderBindings* GetShaderBindings();

private:
  PipelineBindingState m_BindingState;
  PipelineShaderBindings m_ShaderBindings;
  bool m_DumpOnlyUsedBindings{};
  bool m_ShaderBindingsValid{};
  bool m_ShaderBindingsFailed{};
  DescriptorHeapTracker& m_DescriptorService;
  const D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument* m_StateDesc{};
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
};

} // namespace DirectX
} // namespace gits
