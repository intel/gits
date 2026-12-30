// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "computePipelineState.h"
#include "descriptorHeapTracker.h"
#include "descriptorRootSignatureService.h"
#include "commandsAuto.h"
#include "commandsCustom.h"

#include <filesystem>
#include <unordered_map>

namespace gits {
namespace DirectX {

class DispatchOutputsAnalyzer {
public:
  DispatchOutputsAnalyzer();
  ~DispatchOutputsAnalyzer();

  void DumpAnalysisFile();
  void ReadAnalysisFile();
  bool IsAnalysisDone() {
    return std::filesystem::exists(m_AnalysisFilePath);
  }
  std::vector<UavView>* GetUAVs(CommandKey dispatchKey) {
    auto it = m_UAVs.find(dispatchKey);
    return it != m_UAVs.end() ? &it->second : nullptr;
  }

  void DestroyInterface(ObjectKey interfaceKey);
  void CreateComputePipelineState(ID3D12DeviceCreateComputePipelineStateCommand& c);
  void CreatePipelineState(ID3D12Device2CreatePipelineStateCommand& c);
  void LoadComputePipeline(ID3D12PipelineLibraryLoadComputePipelineCommand& c);
  void LoadPipeline(ID3D12PipelineLibrary1LoadPipelineCommand& c);
  void CreateRootSignature(ID3D12DeviceCreateRootSignatureCommand& c);
  void CreateDescriptorHeap(ID3D12DeviceCreateDescriptorHeapCommand& c);
  void CreateRenderTargetView(ID3D12DeviceCreateRenderTargetViewCommand& c);
  void CreateRenderTargetView(ID3D12Device15TryCreateRenderTargetViewCommand& c);
  void CreateDepthStencilView(ID3D12DeviceCreateDepthStencilViewCommand& c);
  void CreateDepthStencilView(ID3D12Device15TryCreateDepthStencilViewCommand& c);
  void CreateShaderResourceView(ID3D12DeviceCreateShaderResourceViewCommand& c);
  void CreateShaderResourceView(ID3D12Device15TryCreateShaderResourceViewCommand& c);
  void CreateUnorderedAccessView(ID3D12DeviceCreateUnorderedAccessViewCommand& c);
  void CreateUnorderedAccessView(ID3D12Device15TryCreateUnorderedAccessViewCommand& c);
  void CreateConstantBufferView(ID3D12DeviceCreateConstantBufferViewCommand& c);
  void CreateConstantBufferView(ID3D12Device15TryCreateConstantBufferViewCommand& c);
  void CreateSampler(ID3D12DeviceCreateSamplerCommand& c);
  void CopyDescriptors(ID3D12DeviceCopyDescriptorsSimpleCommand& c);
  void CopyDescriptors(ID3D12DeviceCopyDescriptorsCommand& c);
  void Reset(ID3D12GraphicsCommandListResetCommand& c);
  void ClearState(ID3D12GraphicsCommandListClearStateCommand& c);
  void SetPipelineState(ID3D12GraphicsCommandListSetPipelineStateCommand& c);
  void Dispatch(ID3D12GraphicsCommandListDispatchCommand& c);
  void ExecuteCommandLists(ID3D12CommandQueueExecuteCommandListsCommand& c);
  void SetComputeRootSignature(ID3D12GraphicsCommandListSetComputeRootSignatureCommand& c);
  void SetComputeRootUnorderedAccessView(
      ID3D12GraphicsCommandListSetComputeRootUnorderedAccessViewCommand& c);
  void SetComputeRootDescriptorTable(
      ID3D12GraphicsCommandListSetComputeRootDescriptorTableCommand& c);

private:
  ComputePipelineState* GetComputeState(ObjectKey commandListKey) {
    auto& states = m_ComputePipelineStates[commandListKey];
    if (states.empty()) {
      states.emplace_back(std::make_unique<ComputePipelineState>(m_DescriptorService, true));
    }
    return states.back().get();
  }
  // Sets the pipeline state to the compute state of the command list, along with its description
  // if the pipeline state is tracked
  void SetPipelineStateDesc(ObjectKey commandListKey, ObjectKey pipelineStateKey);

private:
  std::filesystem::path m_AnalysisFilePath;

  DescriptorHeapTracker m_DescriptorService;
  DescriptorRootSignatureService m_RootSignatureService;

  std::unordered_map<ObjectKey, D3D12_DESCRIPTOR_HEAP_DESC> m_DescriptorHeaps;
  std::unordered_map<ObjectKey, D3D12_ROOT_SIGNATURE_DESC2*> m_RootSignatures;

  std::unordered_map<ObjectKey, std::unique_ptr<D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument>>
      m_ComputePipelineStateDescs;
  std::unordered_map<ObjectKey, std::unique_ptr<D3D12_PIPELINE_STATE_STREAM_DESC_Argument>>
      m_PipelineStateDescs;

  std::unordered_map<ObjectKey, std::vector<std::unique_ptr<ComputePipelineState>>>
      m_ComputePipelineStates;

  std::unordered_map<CommandKey, std::vector<UavView>> m_UAVs;
};

} // namespace DirectX
} // namespace gits
