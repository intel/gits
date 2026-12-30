// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "computePipelineState.h"
#include "arguments.h"
#include "pipelineStateStreamDescDump.h"
#include "stateObjectDump.h"
#include "shaderDump.h"
#include "to_string/toStr.h"
#include "configurationLib.h"
#include "log.h"

#include <fstream>

namespace gits {
namespace DirectX {

namespace {

bool IsDumpFileOpen(const std::ofstream& stream, const std::wstring& dumpName) {
  if (stream.is_open()) {
    return true;
  }
  LOG_ERROR << "PipelineStateDump: cannot create " << std::filesystem::path(dumpName).string();
  return false;
}

} // namespace

ComputePipelineState::ComputePipelineState(DescriptorHeapTracker& descriptorService,
                                           bool dumpOnlyUsedBindings)
    : m_BindingState(descriptorService),
      m_DumpOnlyUsedBindings(dumpOnlyUsedBindings),
      m_DescriptorService(descriptorService) {}

void ComputePipelineState::Reset() {
  m_StateDesc = nullptr;
  m_StateStreamDesc = nullptr;
  m_ShaderBindings.Reset();
  m_ShaderBindingsValid = false;
  m_ShaderBindingsFailed = false;
  m_RootSignatureKey = ObjectKey{};
  m_RootSignatureDesc = nullptr;
  m_BindingState.Reset();
  m_StateObjectKey = ObjectKey{};
  m_StateObject.reset();
  m_StateObjectBindings.Reset();
  m_StateObjectBindingsValid = false;
  m_StateObjectBindingsAvailable = false;
}

void ComputePipelineState::SetRootSignature(ObjectKey rootSignatureKey,
                                            D3D12_ROOT_SIGNATURE_DESC2* desc) {
  if (m_RootSignatureKey != rootSignatureKey) {
    m_RootSignatureKey = rootSignatureKey;
    m_RootSignatureDesc = desc;
    m_BindingState.Reset();
    m_BindingState.SetRootSignature(desc);
  }
}

void ComputePipelineState::SetComputeRoot32BitConstant(
    ID3D12GraphicsCommandListSetComputeRoot32BitConstantCommand& c) {
  m_BindingState.SetConstant(c.m_RootParameterIndex.Value, c.m_SrcData.Value,
                             c.m_DestOffsetIn32BitValues.Value);
}

void ComputePipelineState::SetComputeRoot32BitConstants(
    ID3D12GraphicsCommandListSetComputeRoot32BitConstantsCommand& c) {
  m_BindingState.SetConstants(c.m_RootParameterIndex.Value,
                              static_cast<unsigned*>(c.m_pSrcData.Value),
                              c.m_DestOffsetIn32BitValues.Value, c.m_Num32BitValuesToSet.Value);
}

void ComputePipelineState::SetComputeRootConstantBufferView(
    ID3D12GraphicsCommandListSetComputeRootConstantBufferViewCommand& c) {
  m_BindingState.SetConstantBufferView(c.m_RootParameterIndex.Value,
                                       c.m_BufferLocation.InterfaceKey, c.m_BufferLocation.Offset,
                                       c.m_BufferLocation.Value);
}

void ComputePipelineState::SetComputeRootUnorderedAccessView(
    ID3D12GraphicsCommandListSetComputeRootUnorderedAccessViewCommand& c) {
  m_BindingState.SetUnorderedAccessView(c.m_RootParameterIndex.Value,
                                        c.m_BufferLocation.InterfaceKey, c.m_BufferLocation.Offset,
                                        c.m_BufferLocation.Value);
}

void ComputePipelineState::SetComputeRootShaderResourceView(
    ID3D12GraphicsCommandListSetComputeRootShaderResourceViewCommand& c) {
  m_BindingState.SetShaderResourceView(c.m_RootParameterIndex.Value,
                                       c.m_BufferLocation.InterfaceKey, c.m_BufferLocation.Offset,
                                       c.m_BufferLocation.Value);
}

void ComputePipelineState::SetComputeRootDescriptorTable(
    ID3D12GraphicsCommandListSetComputeRootDescriptorTableCommand& c) {
  m_BindingState.SetDescriptorTable(c.m_RootParameterIndex.Value, c.m_BaseDescriptor.InterfaceKey,
                                    c.m_BaseDescriptor.Index, c.m_BaseDescriptor.Value);
}

const PipelineShaderBindings* ComputePipelineState::GetShaderBindings() {
  if (!m_DumpOnlyUsedBindings) {
    return nullptr;
  }
  if (!m_ShaderBindingsValid) {
    m_ShaderBindingsFailed = false;
    if (m_StateDesc && m_StateDesc->Value) {
      m_ShaderBindings.SetComputePipeline(*m_StateDesc->Value);
    } else if (m_StateStreamDesc && m_StateStreamDesc->Value) {
      m_ShaderBindingsFailed = !m_ShaderBindings.SetPipelineStream(*m_StateStreamDesc->Value);
    } else {
      return nullptr;
    }
    m_ShaderBindingsValid = true;
  }
  return m_ShaderBindingsFailed ? nullptr : &m_ShaderBindings;
}

const PipelineShaderBindings* ComputePipelineState::GetStateObjectBindings() {
  if (!m_DumpOnlyUsedBindings || !m_StateObject) {
    return nullptr;
  }
  if (!m_StateObjectBindingsValid) {
    // Bindings can be filtered only if all the shaders of the state object are known.
    std::vector<D3D12_SHADER_BYTECODE> libraries;
    m_StateObjectBindingsAvailable = m_StateObject->GetLibraries(libraries) && !libraries.empty();
    if (m_StateObjectBindingsAvailable) {
      m_StateObjectBindings.SetLibraries(libraries);
    } else {
      m_StateObjectBindings.Reset();
    }
    m_StateObjectBindingsValid = true;
  }
  return m_StateObjectBindingsAvailable ? &m_StateObjectBindings : nullptr;
}

void ComputePipelineState::Dispatch(ID3D12GraphicsCommandListDispatchCommand& c) {
  m_Dispatch.emplace(c.Key, c.m_ThreadGroupCountX.Value, c.m_ThreadGroupCountY.Value,
                     c.m_ThreadGroupCountZ.Value);
}

void ComputePipelineState::DumpState(const std::wstring& dumpDir) {
  if (m_Dispatch.has_value()) {
    std::wstring dumpName = dumpDir + L"/dispatch_" + keyToWStr(m_Dispatch->Key) + L".txt";
    std::ofstream stream(dumpName);
    if (!IsDumpFileOpen(stream, dumpName)) {
      return;
    }
    stream << m_Dispatch->Key << " Dispatch(" << m_Dispatch->ThreadGroupCountX << ", "
           << m_Dispatch->ThreadGroupCountY << ", " << m_Dispatch->ThreadGroupCountZ << ")\n";
    DumpState(stream);
  } else if (m_ExecuteIndirect.has_value()) {
    std::wstring dumpName =
        dumpDir + L"/execute_indirect_" + keyToWStr(m_ExecuteIndirect->Key) + L".txt";
    std::ofstream stream(dumpName);
    if (!IsDumpFileOpen(stream, dumpName)) {
      return;
    }
    DumpExecuteIndirect(stream, *m_ExecuteIndirect);
    if (m_DispatchRays.has_value()) {
      DumpDispatchRaysState(stream);
    } else {
      DumpState(stream);
    }
  } else if (m_DispatchRays.has_value()) {
    std::wstring dumpName = dumpDir + L"/dispatch_rays_" + keyToWStr(m_DispatchRays->Key) + L".txt";
    std::ofstream stream(dumpName);
    if (!IsDumpFileOpen(stream, dumpName)) {
      return;
    }
    DumpDispatchRays(stream, *m_DispatchRays);
    DumpDispatchRaysState(stream);
  }
}

std::vector<UavView> ComputePipelineState::GetUAVs() {
  return m_BindingState.GetUAVs(GetShaderBindings());
}

void ComputePipelineState::DumpState(std::ofstream& stream) {
  stream << "\n";
  m_BindingState.DumpState(stream, GetShaderBindings(), m_ShaderAccesses.get(),
                           GetCommandSignatureDesc());

  stream << "\n";
  DumpRootSignature(stream);

  stream << "\n";
  if (m_StateDesc) {
    DumpStateDesc(stream);
  } else if (m_StateStreamDesc) {
    DumpPipelineStateStreamDesc(*m_StateStreamDesc, stream);
  }
}

void ComputePipelineState::DumpRootSignature(std::ofstream& stream) {
  stream << "RootSignature O" << m_RootSignatureKey;
  if (m_RootSignatureDesc) {
    stream << " " << toStr(m_RootSignatureDesc->Flags);
  }
  stream << "\n";
}

void ComputePipelineState::DumpDispatchRaysState(std::ofstream& stream) {
  const PipelineShaderBindings* usedBindings = GetStateObjectBindings();

  stream << "\n";
  m_BindingState.DumpState(stream, usedBindings, m_ShaderAccesses.get(), GetCommandSignatureDesc());

  stream << "\n";
  DumpRootSignature(stream);

  stream << "\n";
  DumpShaderTables(stream, *m_DispatchRays, m_StateObject.get(), m_BindingState, usedBindings,
                   m_ShaderAccesses.get());

  stream << "\n";
  if (m_StateObject) {
    DumpStateObject(stream, *m_StateObject);
  } else {
    stream << "StateObject O" << m_StateObjectKey << "\n";
    stream << "\tDescription not available\n";
  }
}

void ComputePipelineState::DumpStateDesc(std::ofstream& stream) {
  if (!m_StateDesc || !m_StateDesc->Value) {
    return;
  }
  const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc = *m_StateDesc->Value;

  stream << "D3D12_COMPUTE_PIPELINE_STATE_DESC\n";
  stream << "\tRootSignature O" << m_StateDesc->RootSignatureKey << "\n";

  DumpShader(stream, "CS", desc.CS);

  stream << "\tNodeMask 0x" << std::hex << desc.NodeMask << std::dec << "\n";
  stream << "\tCachedPSO.CachedBlobSizeInBytes " << desc.CachedPSO.CachedBlobSizeInBytes << "\n";

  stream << "\tFlags " << toStr(desc.Flags) << "\n";
}

} // namespace DirectX
} // namespace gits
