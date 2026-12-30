// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "dispatchOutputsAnalyzer.h"
#include "arguments.h"
#include "configurationLib.h"

#include <fstream>
#include <wrl/client.h>

namespace gits {
namespace DirectX {

DispatchOutputsAnalyzer::DispatchOutputsAnalyzer() {
  const auto& config = Configurator::Get();
  if (config.directx.features.dispatchOutputsDump.analysisFilePath == "") {
    m_AnalysisFilePath = config.common.player.streamDir.filename().string() + "_frames-" +
                         config.directx.features.dispatchOutputsDump.frames +
                         "_DispatchOutputsDumpAnalysis.txt";
  } else {
    m_AnalysisFilePath = config.directx.features.dispatchOutputsDump.analysisFilePath;
    if (!std::filesystem::exists(m_AnalysisFilePath)) {
      LOG_ERROR << "DispatchOutputsDump - provided analysis file path does not exist: "
                << m_AnalysisFilePath;
      GITS_ASSERT(false && "analysis file path set, but does not exist");
    }
  }
}

DispatchOutputsAnalyzer::~DispatchOutputsAnalyzer() {
  ReleaseShaderReflection();
}

void DispatchOutputsAnalyzer::DumpAnalysisFile() {
  std::ofstream stream(m_AnalysisFilePath);
  if (!stream) {
    LOG_ERROR << "DispatchOutputsDump - cannot create analysis file: " << m_AnalysisFilePath;
    return;
  }
  for (const auto& [commandKey, uavs] : m_UAVs) {
    stream << commandKey << " " << uavs.size();
    for (const UavView& uav : uavs) {
      stream << " " << uav.ResourceKey << " " << uav.HasDesc << " " << uav.MipSlice << " "
             << uav.FirstArraySlice << " " << uav.ArraySize << " " << uav.PlaneSlice;
    }
    stream << "\n";
  }
}

void DispatchOutputsAnalyzer::ReadAnalysisFile() {
  m_UAVs.clear();
  std::ifstream stream(m_AnalysisFilePath);
  if (!stream) {
    LOG_ERROR << "DispatchOutputsDump - cannot open analysis file: " << m_AnalysisFilePath;
    return;
  }
  CommandKey commandKey{};
  size_t count{};
  while (stream >> commandKey >> count) {
    std::vector<UavView>& uavs = m_UAVs[commandKey];
    uavs.reserve(count);
    for (size_t i = 0; i < count; ++i) {
      UavView uav{};
      if (!(stream >> uav.ResourceKey >> uav.HasDesc >> uav.MipSlice >> uav.FirstArraySlice >>
            uav.ArraySize >> uav.PlaneSlice)) {
        LOG_ERROR << "DispatchOutputsDump - malformed analysis file: " << m_AnalysisFilePath;
        return;
      }
      uavs.push_back(uav);
    }
  }
}

void DispatchOutputsAnalyzer::DestroyInterface(ObjectKey interfaceKey) {
  m_DescriptorService.DestroyObject(interfaceKey);
  m_ComputePipelineStates.erase(interfaceKey);
}

void DispatchOutputsAnalyzer::CreateComputePipelineState(
    ID3D12DeviceCreateComputePipelineStateCommand& c) {
  m_ComputePipelineStateDescs.emplace(
      c.m_ppPipelineState.Key,
      std::make_unique<D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument>(c.m_pDesc));
}

void DispatchOutputsAnalyzer::CreatePipelineState(ID3D12Device2CreatePipelineStateCommand& c) {
  m_PipelineStateDescs.emplace(
      c.m_ppPipelineState.Key,
      std::make_unique<D3D12_PIPELINE_STATE_STREAM_DESC_Argument>(c.m_pDesc));
}

// A pipeline state loaded again from a pipeline library keeps its key and the desc stored first.
void DispatchOutputsAnalyzer::LoadComputePipeline(
    ID3D12PipelineLibraryLoadComputePipelineCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  m_ComputePipelineStateDescs.emplace(
      c.m_ppPipelineState.Key,
      std::make_unique<D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument>(c.m_pDesc));
}

void DispatchOutputsAnalyzer::LoadPipeline(ID3D12PipelineLibrary1LoadPipelineCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  m_PipelineStateDescs.emplace(
      c.m_ppPipelineState.Key,
      std::make_unique<D3D12_PIPELINE_STATE_STREAM_DESC_Argument>(c.m_pDesc));
}

void DispatchOutputsAnalyzer::CreateRootSignature(ID3D12DeviceCreateRootSignatureCommand& c) {
  Microsoft::WRL::ComPtr<ID3D12VersionedRootSignatureDeserializer> deserializer;
  HRESULT hr = D3D12CreateVersionedRootSignatureDeserializer(
      c.m_pBlobWithRootSignature.Value, c.m_blobLengthInBytes.Value, IID_PPV_ARGS(&deserializer));
  GITS_ASSERT(hr == S_OK);
  const D3D12_VERSIONED_ROOT_SIGNATURE_DESC* versionedDesc{};
  hr = deserializer->GetRootSignatureDescAtVersion(D3D_ROOT_SIGNATURE_VERSION_1_2, &versionedDesc);
  GITS_ASSERT(hr == S_OK);
  D3D12_ROOT_SIGNATURE_DESC2* desc = new D3D12_ROOT_SIGNATURE_DESC2(versionedDesc->Desc_1_2);
  desc->pParameters = new D3D12_ROOT_PARAMETER1[desc->NumParameters];
  memcpy(const_cast<D3D12_ROOT_PARAMETER1*>(desc->pParameters), versionedDesc->Desc_1_0.pParameters,
         desc->NumParameters * sizeof(D3D12_ROOT_PARAMETER1));
  for (unsigned i = 0; i < desc->NumParameters; ++i) {
    if (desc->pParameters[i].ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
      const_cast<D3D12_ROOT_PARAMETER1*>(desc->pParameters)[i].DescriptorTable.pDescriptorRanges =
          new D3D12_DESCRIPTOR_RANGE1[desc->pParameters[i].DescriptorTable.NumDescriptorRanges];
      memcpy(const_cast<D3D12_DESCRIPTOR_RANGE1*>(
                 desc->pParameters[i].DescriptorTable.pDescriptorRanges),
             versionedDesc->Desc_1_0.pParameters[i].DescriptorTable.pDescriptorRanges,
             desc->pParameters[i].DescriptorTable.NumDescriptorRanges *
                 sizeof(D3D12_DESCRIPTOR_RANGE1));
    }
  }
  desc->pStaticSamplers = new D3D12_STATIC_SAMPLER_DESC1[desc->NumStaticSamplers];
  memcpy(const_cast<D3D12_STATIC_SAMPLER_DESC1*>(desc->pStaticSamplers),
         versionedDesc->Desc_1_0.pStaticSamplers,
         desc->NumStaticSamplers * sizeof(D3D12_STATIC_SAMPLER_DESC1));
  m_RootSignatures[c.m_ppvRootSignature.Key] = desc;
}

void DispatchOutputsAnalyzer::CreateDescriptorHeap(ID3D12DeviceCreateDescriptorHeapCommand& c) {
  m_DescriptorHeaps[c.m_ppvHeap.Key] = *c.m_pDescriptorHeapDesc.Value;
}

void DispatchOutputsAnalyzer::CreateRenderTargetView(ID3D12DeviceCreateRenderTargetViewCommand& c) {
  auto* descriptor = new DescriptorHeapTracker::Descriptor{};
  descriptor->HeapKey = c.m_DestDescriptor.InterfaceKey;
  descriptor->DescriptorIndex = c.m_DestDescriptor.Index;
  descriptor->ResourceKey = c.m_pResource.Key;
  descriptor->Type = DescriptorHeapTracker::Descriptor::DescriptorType::RTV;
  if (c.m_pDesc.Value) {
    descriptor->RenderTargetViewDesc = *c.m_pDesc.Value;
    descriptor->IsDesc = true;
  }
  m_DescriptorService.CreateDescriptor(descriptor);
}

void DispatchOutputsAnalyzer::CreateRenderTargetView(
    ID3D12Device15TryCreateRenderTargetViewCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  auto* descriptor = new DescriptorHeapTracker::Descriptor{};
  descriptor->HeapKey = c.m_DestDescriptor.InterfaceKey;
  descriptor->DescriptorIndex = c.m_DestDescriptor.Index;
  descriptor->ResourceKey = c.m_pResource.Key;
  descriptor->Type = DescriptorHeapTracker::Descriptor::DescriptorType::RTV;
  if (c.m_pDesc.Value) {
    descriptor->RenderTargetViewDesc = *c.m_pDesc.Value;
    descriptor->IsDesc = true;
  }
  m_DescriptorService.CreateDescriptor(descriptor);
}

void DispatchOutputsAnalyzer::CreateDepthStencilView(ID3D12DeviceCreateDepthStencilViewCommand& c) {
  auto* descriptor = new DescriptorHeapTracker::Descriptor{};
  descriptor->HeapKey = c.m_DestDescriptor.InterfaceKey;
  descriptor->DescriptorIndex = c.m_DestDescriptor.Index;
  descriptor->ResourceKey = c.m_pResource.Key;
  descriptor->Type = DescriptorHeapTracker::Descriptor::DescriptorType::DSV;
  if (c.m_pDesc.Value) {
    descriptor->DepthStencilViewDesc = *c.m_pDesc.Value;
    descriptor->IsDesc = true;
  }
  m_DescriptorService.CreateDescriptor(descriptor);
}

void DispatchOutputsAnalyzer::CreateDepthStencilView(
    ID3D12Device15TryCreateDepthStencilViewCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  auto* descriptor = new DescriptorHeapTracker::Descriptor{};
  descriptor->HeapKey = c.m_DestDescriptor.InterfaceKey;
  descriptor->DescriptorIndex = c.m_DestDescriptor.Index;
  descriptor->ResourceKey = c.m_pResource.Key;
  descriptor->Type = DescriptorHeapTracker::Descriptor::DescriptorType::DSV;
  if (c.m_pDesc.Value) {
    descriptor->DepthStencilViewDesc = *c.m_pDesc.Value;
    descriptor->IsDesc = true;
  }
  m_DescriptorService.CreateDescriptor(descriptor);
}

void DispatchOutputsAnalyzer::CreateShaderResourceView(
    ID3D12DeviceCreateShaderResourceViewCommand& c) {
  auto* descriptor = new DescriptorHeapTracker::Descriptor{};
  descriptor->HeapKey = c.m_DestDescriptor.InterfaceKey;
  descriptor->DescriptorIndex = c.m_DestDescriptor.Index;
  descriptor->ResourceKey = c.m_pResource.Key;
  descriptor->Type = DescriptorHeapTracker::Descriptor::DescriptorType::SRV;
  if (c.m_pDesc.Value) {
    descriptor->ShaderResourceViewDesc = *c.m_pDesc.Value;
    descriptor->IsDesc = true;
    descriptor->RaytracingLocationKey = c.m_pDesc.RaytracingLocationKey;
    descriptor->RaytracingLocationOffset = c.m_pDesc.RaytracingLocationOffset;
  }
  m_DescriptorService.CreateDescriptor(descriptor);
}

void DispatchOutputsAnalyzer::CreateShaderResourceView(
    ID3D12Device15TryCreateShaderResourceViewCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  auto* descriptor = new DescriptorHeapTracker::Descriptor{};
  descriptor->HeapKey = c.m_DestDescriptor.InterfaceKey;
  descriptor->DescriptorIndex = c.m_DestDescriptor.Index;
  descriptor->ResourceKey = c.m_pResource.Key;
  descriptor->Type = DescriptorHeapTracker::Descriptor::DescriptorType::SRV;
  if (c.m_pDesc.Value) {
    descriptor->ShaderResourceViewDesc = *c.m_pDesc.Value;
    descriptor->IsDesc = true;
    descriptor->RaytracingLocationKey = c.m_pDesc.RaytracingLocationKey;
    descriptor->RaytracingLocationOffset = c.m_pDesc.RaytracingLocationOffset;
  }
  m_DescriptorService.CreateDescriptor(descriptor);
}

void DispatchOutputsAnalyzer::CreateConstantBufferView(
    ID3D12DeviceCreateConstantBufferViewCommand& c) {
  auto* descriptor = new DescriptorHeapTracker::Descriptor{};
  descriptor->HeapKey = c.m_DestDescriptor.InterfaceKey;
  descriptor->DescriptorIndex = c.m_DestDescriptor.Index;
  descriptor->ResourceKey = c.m_pDesc.BufferLocationKey;
  descriptor->Type = DescriptorHeapTracker::Descriptor::DescriptorType::CBV;
  if (c.m_pDesc.Value) {
    descriptor->ConstantBufferViewDesc = *c.m_pDesc.Value;
    descriptor->IsDesc = true;
  }
  m_DescriptorService.CreateDescriptor(descriptor);
}

void DispatchOutputsAnalyzer::CreateConstantBufferView(
    ID3D12Device15TryCreateConstantBufferViewCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  auto* descriptor = new DescriptorHeapTracker::Descriptor{};
  descriptor->HeapKey = c.m_DestDescriptor.InterfaceKey;
  descriptor->DescriptorIndex = c.m_DestDescriptor.Index;
  descriptor->ResourceKey = c.m_pDesc.BufferLocationKey;
  descriptor->Type = DescriptorHeapTracker::Descriptor::DescriptorType::CBV;
  if (c.m_pDesc.Value) {
    descriptor->ConstantBufferViewDesc = *c.m_pDesc.Value;
    descriptor->IsDesc = true;
  }
  m_DescriptorService.CreateDescriptor(descriptor);
}

void DispatchOutputsAnalyzer::CreateSampler(ID3D12DeviceCreateSamplerCommand& c) {
  auto* descriptor = new DescriptorHeapTracker::Descriptor{};
  descriptor->HeapKey = c.m_DestDescriptor.InterfaceKey;
  descriptor->DescriptorIndex = c.m_DestDescriptor.Index;
  descriptor->Type = DescriptorHeapTracker::Descriptor::DescriptorType::Sampler;
  if (c.m_pDesc.Value) {
    descriptor->SamplerDesc = *c.m_pDesc.Value;
    descriptor->IsDesc = true;
  }
  m_DescriptorService.CreateDescriptor(descriptor);
}

void DispatchOutputsAnalyzer::CreateUnorderedAccessView(
    ID3D12DeviceCreateUnorderedAccessViewCommand& c) {
  auto* descriptor = new DescriptorHeapTracker::Descriptor{};
  descriptor->HeapKey = c.m_DestDescriptor.InterfaceKey;
  descriptor->DescriptorIndex = c.m_DestDescriptor.Index;
  descriptor->ResourceKey = c.m_pResource.Key;
  descriptor->UavCounterResourceKey = c.m_pCounterResource.Key;
  descriptor->Type = DescriptorHeapTracker::Descriptor::DescriptorType::UAV;
  if (c.m_pDesc.Value) {
    descriptor->UnorderedAccessViewDesc = *c.m_pDesc.Value;
    descriptor->IsDesc = true;
  }
  m_DescriptorService.CreateDescriptor(descriptor);
}

void DispatchOutputsAnalyzer::CreateUnorderedAccessView(
    ID3D12Device15TryCreateUnorderedAccessViewCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  auto* descriptor = new DescriptorHeapTracker::Descriptor{};
  descriptor->HeapKey = c.m_DestDescriptor.InterfaceKey;
  descriptor->DescriptorIndex = c.m_DestDescriptor.Index;
  descriptor->ResourceKey = c.m_pResource.Key;
  descriptor->UavCounterResourceKey = c.m_pCounterResource.Key;
  descriptor->Type = DescriptorHeapTracker::Descriptor::DescriptorType::UAV;
  if (c.m_pDesc.Value) {
    descriptor->UnorderedAccessViewDesc = *c.m_pDesc.Value;
    descriptor->IsDesc = true;
  }
  m_DescriptorService.CreateDescriptor(descriptor);
}

void DispatchOutputsAnalyzer::CopyDescriptors(ID3D12DeviceCopyDescriptorsSimpleCommand& c) {
  m_DescriptorService.CopyDescriptors(c);
}

void DispatchOutputsAnalyzer::CopyDescriptors(ID3D12DeviceCopyDescriptorsCommand& c) {
  m_DescriptorService.CopyDescriptors(c);
}

void DispatchOutputsAnalyzer::Reset(ID3D12GraphicsCommandListResetCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  m_ComputePipelineStates.erase(c.m_Object.Key);
  if (c.m_pInitialState.Key) {
    SetPipelineStateDesc(c.m_Object.Key, c.m_pInitialState.Key);
  }
}

// The pipeline state, the root signature and the bindings set so far are lost.
void DispatchOutputsAnalyzer::ClearState(ID3D12GraphicsCommandListClearStateCommand& c) {
  GetComputeState(c.m_Object.Key)->Reset();
  if (c.m_pPipelineState.Key) {
    SetPipelineStateDesc(c.m_Object.Key, c.m_pPipelineState.Key);
  }
}

void DispatchOutputsAnalyzer::SetPipelineState(
    ID3D12GraphicsCommandListSetPipelineStateCommand& c) {
  if (c.m_pPipelineState.Key) {
    SetPipelineStateDesc(c.m_Object.Key, c.m_pPipelineState.Key);
  }
}

void DispatchOutputsAnalyzer::SetPipelineStateDesc(ObjectKey commandListKey,
                                                   ObjectKey pipelineStateKey) {
  ComputePipelineState* computeState = GetComputeState(commandListKey);
  if (auto it = m_ComputePipelineStateDescs.find(pipelineStateKey);
      it != m_ComputePipelineStateDescs.end()) {
    computeState->SetStateDesc(pipelineStateKey, it->second.get());
    return;
  }
  if (auto it = m_PipelineStateDescs.find(pipelineStateKey); it != m_PipelineStateDescs.end()) {
    computeState->SetStateDesc(pipelineStateKey, it->second.get());
    return;
  }
  // Untracked pipeline state (e.g. a graphics one): drop the previous descriptors and
  // reflection so the analysis falls back to all bindings.
  computeState->ClearStateDesc(pipelineStateKey);
}

void DispatchOutputsAnalyzer::Dispatch(ID3D12GraphicsCommandListDispatchCommand& c) {
  ComputePipelineState* state = GetComputeState(c.m_Object.Key);
  m_ComputePipelineStates[c.m_Object.Key].emplace_back(new ComputePipelineState(*state));
  state->Dispatch(c);
}

void DispatchOutputsAnalyzer::ExecuteCommandLists(ID3D12CommandQueueExecuteCommandListsCommand& c) {
  for (unsigned i = 0; i < c.m_NumCommandLists.Value; ++i) {
    ObjectKey commandListKey = c.m_ppCommandLists.Keys[i];
    auto itCompute = m_ComputePipelineStates.find(commandListKey);
    if (itCompute != m_ComputePipelineStates.end()) {
      for (auto& state : itCompute->second) {
        if (state->GetDispatchKey()) {
          std::vector<UavView> uavs = state->GetUAVs();
          if (!uavs.empty()) {
            m_UAVs[state->GetDispatchKey()] = uavs;
          }
        }
      }
    }
  }
}

void DispatchOutputsAnalyzer::SetComputeRootSignature(
    ID3D12GraphicsCommandListSetComputeRootSignatureCommand& c) {
  ComputePipelineState* computeState = GetComputeState(c.m_Object.Key);
  D3D12_ROOT_SIGNATURE_DESC2* desc{};
  if (c.m_pRootSignature.Key) {
    auto it = m_RootSignatures.find(c.m_pRootSignature.Key);
    GITS_ASSERT(it != m_RootSignatures.end());
    desc = it->second;
  }
  computeState->SetRootSignature(c.m_pRootSignature.Key, desc);
}

void DispatchOutputsAnalyzer::SetComputeRootUnorderedAccessView(
    ID3D12GraphicsCommandListSetComputeRootUnorderedAccessViewCommand& c) {
  ComputePipelineState* computeState = GetComputeState(c.m_Object.Key);
  computeState->SetComputeRootUnorderedAccessView(c);
}

void DispatchOutputsAnalyzer::SetComputeRootDescriptorTable(
    ID3D12GraphicsCommandListSetComputeRootDescriptorTableCommand& c) {
  ComputePipelineState* computeState = GetComputeState(c.m_Object.Key);
  computeState->SetComputeRootDescriptorTable(c);
}

} // namespace DirectX
} // namespace gits
