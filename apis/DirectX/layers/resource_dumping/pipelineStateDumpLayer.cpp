// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "pipelineStateDumpLayer.h"
#include "shaderDisassembler.h"
#include "configurationLib.h"
#include "log.h"
#include "to_string/toStr.h"

#include <fstream>
#include <wrl/client.h>

namespace gits {
namespace DirectX {

namespace {

// Tells if ExecuteIndirect with the command signature draws, it dispatches otherwise
bool IsGraphicsCommandSignature(const D3D12_COMMAND_SIGNATURE_DESC& desc) {
  for (unsigned i = 0; i < desc.NumArgumentDescs; ++i) {
    switch (desc.pArgumentDescs[i].Type) {
    case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW:
    case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED:
    case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH:
      return true;
    default:
      break;
    }
  }
  return false;
}

} // namespace

PipelineStateDumpLayer::PipelineStateDumpLayer()
    : Layer("PipelineStateDump"),
      m_CommandKeys(Configurator::Get().directx.features.pipelineStateDump.commandKeys),
      m_InstrumentationService(
          Configurator::Get().directx.features.pipelineStateDump.instrumentShaders,
          m_RootSignatures,
          m_GraphicsPipelineStateDescs,
          m_ComputePipelineStateDescs,
          m_PipelineStateDescs,
          m_StateObjectTracker,
          m_BufferReadback) {
  const std::filesystem::path& dumpDir =
      Configurator::Get().common.player.outputDir.empty()
          ? Configurator::Get().common.player.streamDir / "pipelineStates"
          : Configurator::Get().common.player.outputDir;
  if (!dumpDir.empty() && !std::filesystem::exists(dumpDir)) {
    std::filesystem::create_directories(dumpDir);
  }
  m_DumpDir = dumpDir;
  m_DumpOnlyUsedBindings =
      Configurator::Get().directx.features.pipelineStateDump.dumpOnlyUsedBindings;
  m_GpuAddressService.EnablePlayerAddressLookup();
  LoadExecuteIndirectDispatchRays();
}

void PipelineStateDumpLayer::LoadExecuteIndirectDispatchRays() {
  std::ifstream stream(Configurator::Get().common.player.streamDir /
                       "executeIndirectRaytracing.txt");
  while (true) {
    CommandKey callKey{};
    D3D12_DISPATCH_RAYS_DESC desc{};
    stream >> callKey;
    if (!stream) {
      break;
    }
    stream >> desc.RayGenerationShaderRecord.StartAddress >>
        desc.RayGenerationShaderRecord.SizeInBytes;
    stream >> desc.MissShaderTable.StartAddress >> desc.MissShaderTable.SizeInBytes >>
        desc.MissShaderTable.StrideInBytes;
    stream >> desc.HitGroupTable.StartAddress >> desc.HitGroupTable.SizeInBytes >>
        desc.HitGroupTable.StrideInBytes;
    stream >> desc.CallableShaderTable.StartAddress >> desc.CallableShaderTable.SizeInBytes >>
        desc.CallableShaderTable.StrideInBytes;
    stream >> desc.Width >> desc.Height >> desc.Depth;
    m_ExecuteIndirectDispatchRays[callKey] = desc;
  }
}

PipelineStateDumpLayer::~PipelineStateDumpLayer() {
  // Dump states still waiting for a fence that was never signaled, before anything is freed.
  for (auto& [queueKey, events] : m_GpuExecutionTracker.GetQueueEvents()) {
    for (GpuExecutionTracker::QueueEvent* event : events) {
      if (event->Kind != GpuExecutionTracker::QueueEventKind::Execute) {
        continue;
      }
      LOG_WARNING << "PipelineStateDump: dumping states of ExecuteCommandLists call "
                  << event->CallKey << " on queue O" << keyToStr(queueKey)

                  << " that is still waiting on a fence at the end of the stream";
      PipelineStatesDump* dump = static_cast<PipelineStatesDump*>(event);
      for (auto& state : dump->ComputeStates) {
        state->DumpState(m_DumpDir);
      }
      for (auto& state : dump->GraphicsStates) {
        state->DumpState(m_DumpDir);
      }
      delete dump;
    }
  }
  m_GpuExecutionTracker.GetQueueEvents().clear();
  for (auto& it : m_RootSignatures) {
    D3D12_ROOT_SIGNATURE_DESC2* desc = it.second;
    for (unsigned i = 0; i < desc->NumParameters; ++i) {
      if (desc->pParameters[i].ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
        delete[] desc->pParameters[i].DescriptorTable.pDescriptorRanges;
      }
    }
    delete[] desc->pParameters;
    delete[] desc->pStaticSamplers;
  }
  ReleaseShaderReflection();
  ReleaseShaderDisassembler();
}

void PipelineStateDumpLayer::Post(IUnknownReleaseCommand& c) {
  if (c.m_Result.Value == 0) {
    m_DescriptorService.DestroyObject(c.m_Object.Key);
    m_GpuAddressService.DestroyInterface(c.m_Object.Key);
    m_DescriptorHandleService.DestroyHeap(c.m_Object.Key);
    m_InstrumentationService.DestroyInterface(c.m_Object.Key);
    m_StateObjectTracker.DestroyInterface(c.m_Object.Key);
    m_BufferKeys.erase(c.m_Object.Key);
    // States of an executed command list waiting to be dumped are copies
    m_ComputePipelineStates.erase(c.m_Object.Key);
    m_GraphicsPipelineStates.erase(c.m_Object.Key);
  }
}

void PipelineStateDumpLayer::Post(IUnknownQueryInterfaceCommand& c) {
  m_StateObjectTracker.QueryInterface(c);
}

// Handled before the calls, as shader instrumentation can't be enabled once a device exists.
void PipelineStateDumpLayer::Pre(D3D12CreateDeviceCommand& c) {
  m_InstrumentationService.CreateDevice(c);
}

void PipelineStateDumpLayer::Pre(ID3D12DeviceFactoryCreateDeviceCommand& c) {
  m_InstrumentationService.CreateDevice(c);
}

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateGraphicsPipelineStateCommand& c) {
  m_GraphicsPipelineStateDescs.emplace(
      c.m_ppPipelineState.Key,
      std::make_unique<D3D12_GRAPHICS_PIPELINE_STATE_DESC_Argument>(c.m_pDesc));
}

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateComputePipelineStateCommand& c) {
  m_ComputePipelineStateDescs.emplace(
      c.m_ppPipelineState.Key,
      std::make_unique<D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument>(c.m_pDesc));
}

void PipelineStateDumpLayer::Post(INTC_D3D12_CreateComputePipelineStateCommand& c) {
  if (c.m_Result.Value != S_OK || !c.m_pDesc.Value) {
    return;
  }
  m_IntelComputePipelineStateDescs.emplace(
      c.m_ppPipelineState.Key,
      std::make_unique<PointerArgument<INTC_D3D12_COMPUTE_PIPELINE_STATE_DESC>>(c.m_pDesc));
}

void PipelineStateDumpLayer::Post(ID3D12Device2CreatePipelineStateCommand& c) {
  m_PipelineStateDescs.emplace(
      c.m_ppPipelineState.Key,
      std::make_unique<D3D12_PIPELINE_STATE_STREAM_DESC_Argument>(c.m_pDesc));
}

// A pipeline state loaded again from a pipeline library keeps its key and the desc stored first.
void PipelineStateDumpLayer::Post(ID3D12PipelineLibraryLoadGraphicsPipelineCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  m_GraphicsPipelineStateDescs.emplace(
      c.m_ppPipelineState.Key,
      std::make_unique<D3D12_GRAPHICS_PIPELINE_STATE_DESC_Argument>(c.m_pDesc));
}

void PipelineStateDumpLayer::Post(ID3D12PipelineLibraryLoadComputePipelineCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  m_ComputePipelineStateDescs.emplace(
      c.m_ppPipelineState.Key,
      std::make_unique<D3D12_COMPUTE_PIPELINE_STATE_DESC_Argument>(c.m_pDesc));
}

void PipelineStateDumpLayer::Post(ID3D12PipelineLibrary1LoadPipelineCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  m_PipelineStateDescs.emplace(
      c.m_ppPipelineState.Key,
      std::make_unique<D3D12_PIPELINE_STATE_STREAM_DESC_Argument>(c.m_pDesc));
}

void PipelineStateDumpLayer::Post(ID3D12Device5CreateStateObjectCommand& c) {
  m_StateObjectTracker.CreateStateObject(c);
}

void PipelineStateDumpLayer::Post(ID3D12Device7AddToStateObjectCommand& c) {
  m_StateObjectTracker.AddToStateObject(c);
}

// Handled before the call, which replaces the shader identifier from the stream.
void PipelineStateDumpLayer::Pre(ID3D12StateObjectPropertiesGetShaderIdentifierCommand& c) {
  m_StateObjectTracker.GetShaderIdentifier(c);
}

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateRootSignatureCommand& c) {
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

  m_InstrumentationService.CreateRootSignature(c);
}

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateDescriptorHeapCommand& c) {
  m_InstrumentationService.CreateDescriptorHeap(c);
}

// Handled before the call, which replaces the descriptor handle from the stream.
void PipelineStateDumpLayer::Pre(ID3D12DescriptorHeapGetGPUDescriptorHandleForHeapStartCommand& c) {
  if (c.Skip || !c.m_Object.Value) {
    return;
  }
  m_DescriptorHandleService.AddCaptureHandle(c.m_Object.Value, c.m_Object.Key, c.m_Result.Value);
}

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateCommandSignatureCommand& c) {
  if (c.Skip || c.m_Result.Value != S_OK || !c.m_pDesc.Value) {
    return;
  }
  ExecuteIndirectCommandSignature& commandSignature =
      m_CommandSignatures[c.m_ppvCommandSignature.Key];
  commandSignature.Key = c.m_ppvCommandSignature.Key;
  commandSignature.RootSignatureKey = c.m_pRootSignature.Key;
  commandSignature.Desc =
      std::make_unique<PointerArgument<D3D12_COMMAND_SIGNATURE_DESC>>(c.m_pDesc);
}

// Argument and count buffers of ExecuteIndirect and shader tables of DispatchRays are read back
// from the GPU, which needs their states and the addresses they contain resolved to resources.
template <typename Command, typename State>
void PipelineStateDumpLayer::AddBuffer(Command& c, State initialState, ObjectKey heapKey) {
  if (c.Skip || c.m_Result.Value != S_OK || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  ID3D12Resource* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
  D3D12_RESOURCE_DESC desc = resource->GetDesc();
  if (desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
    return;
  }
  if (heapKey) {
    m_GpuAddressService.CreatePlacedResource(heapKey, c.m_ppvResource.Key, desc.Flags,
                                             initialState);
  }
  m_BufferKeys.insert(c.m_ppvResource.Key);
  m_ResourceStateTracker.AddResource(resource, c.m_ppvResource.Key, initialState);
}

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateCommittedResourceCommand& c) {
  AddBuffer(c, c.m_InitialResourceState.Value);
}

void PipelineStateDumpLayer::Post(ID3D12Device4CreateCommittedResource1Command& c) {
  AddBuffer(c, c.m_InitialResourceState.Value);
}

void PipelineStateDumpLayer::Post(ID3D12Device8CreateCommittedResource2Command& c) {
  AddBuffer(c, c.m_InitialResourceState.Value);
}

void PipelineStateDumpLayer::Post(ID3D12Device10CreateCommittedResource3Command& c) {
  AddBuffer(c, c.m_InitialLayout.Value);
}

void PipelineStateDumpLayer::Post(ID3D12Device16CreateCommittedResource4Command& c) {
  AddBuffer(c, c.m_InitialLayout.Value);
}

void PipelineStateDumpLayer::Post(INTC_D3D12_CreateCommittedResourceCommand& c) {
  AddBuffer(c, c.m_InitialResourceState.Value);
}

void PipelineStateDumpLayer::Post(ID3D12DeviceCreatePlacedResourceCommand& c) {
  AddBuffer(c, c.m_InitialState.Value, c.m_pHeap.Key);
}

void PipelineStateDumpLayer::Post(ID3D12Device8CreatePlacedResource1Command& c) {
  AddBuffer(c, c.m_InitialState.Value, c.m_pHeap.Key);
}

void PipelineStateDumpLayer::Post(ID3D12Device10CreatePlacedResource2Command& c) {
  AddBuffer(c, c.m_InitialLayout.Value, c.m_pHeap.Key);
}

void PipelineStateDumpLayer::Post(ID3D12Device16CreatePlacedResource3Command& c) {
  AddBuffer(c, c.m_InitialLayout.Value, c.m_pHeap.Key);
}

void PipelineStateDumpLayer::Post(INTC_D3D12_CreatePlacedResourceCommand& c) {
  AddBuffer(c, c.m_InitialState.Value, c.m_pHeap.Key);
}

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateReservedResourceCommand& c) {
  AddBuffer(c, c.m_InitialState.Value);
}

void PipelineStateDumpLayer::Post(ID3D12Device4CreateReservedResource1Command& c) {
  AddBuffer(c, c.m_InitialState.Value);
}

void PipelineStateDumpLayer::Post(ID3D12Device10CreateReservedResource2Command& c) {
  AddBuffer(c, c.m_InitialLayout.Value);
}

void PipelineStateDumpLayer::Post(INTC_D3D12_CreateReservedResourceCommand& c) {
  AddBuffer(c, c.m_InitialState.Value);
}

void PipelineStateDumpLayer::Pre(ID3D12ResourceGetGPUVirtualAddressCommand& c) {
  if (c.Skip || !c.m_Object.Value) {
    return;
  }
  D3D12_RESOURCE_DESC desc = c.m_Object.Value->GetDesc();
  if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
    m_GpuAddressService.AddGpuCaptureAddress(c.Key, c.m_Object.Value, c.m_Object.Key, desc.Width,
                                             c.m_Result.Value);
  }
}

void PipelineStateDumpLayer::Post(ID3D12ResourceGetGPUVirtualAddressCommand& c) {
  if (c.Skip || !c.m_Object.Value) {
    return;
  }
  D3D12_RESOURCE_DESC desc = c.m_Object.Value->GetDesc();
  if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
    m_GpuAddressService.AddGpuPlayerAddress(c.Key, c.m_Object.Value, c.m_Object.Key, desc.Width,
                                            c.m_Result.Value);
  }
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListResourceBarrierCommand& c) {
  if (c.Skip || !c.m_Object.Value) {
    return;
  }
  m_ResourceStateTracker.ResourceBarrier(c.m_Object.Value, c.m_pBarriers.Value,
                                         c.m_NumBarriers.Value, c.m_pBarriers.ResourceKeys.data());
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList7BarrierCommand& c) {
  if (c.Skip || !c.m_Object.Value) {
    return;
  }
  m_ResourceStateTracker.ResourceBarrier(c.m_Object.Value, c.m_pBarrierGroups.Value,
                                         static_cast<unsigned>(c.m_pBarrierGroups.Size),
                                         c.m_pBarrierGroups.ObjectKeys.data());
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList11WaitBarrierCommand& c) {
  if (c.Skip || !c.m_Object.Value) {
    return;
  }
  m_ResourceStateTracker.ResourceBarrier(c.m_Object.Value, c.m_pBarrierGroups.Value,
                                         static_cast<unsigned>(c.m_pBarrierGroups.Size),
                                         c.m_pBarrierGroups.ObjectKeys.data());
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList11SignalBarrierCommand& c) {
  if (c.Skip || !c.m_Object.Value) {
    return;
  }
  m_ResourceStateTracker.ResourceBarrier(c.m_Object.Value, c.m_pBarrierGroups.Value,
                                         static_cast<unsigned>(c.m_pBarrierGroups.Size),
                                         c.m_pBarrierGroups.ObjectKeys.data());
}

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateRenderTargetViewCommand& c) {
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

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateDepthStencilViewCommand& c) {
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

void PipelineStateDumpLayer::Post(ID3D12Device15TryCreateRenderTargetViewCommand& c) {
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

void PipelineStateDumpLayer::Post(ID3D12Device15TryCreateDepthStencilViewCommand& c) {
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

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateShaderResourceViewCommand& c) {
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

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateUnorderedAccessViewCommand& c) {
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

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateConstantBufferViewCommand& c) {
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

void PipelineStateDumpLayer::Post(ID3D12Device15TryCreateShaderResourceViewCommand& c) {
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

void PipelineStateDumpLayer::Post(ID3D12Device15TryCreateUnorderedAccessViewCommand& c) {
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

void PipelineStateDumpLayer::Post(ID3D12Device15TryCreateConstantBufferViewCommand& c) {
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

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateSamplerCommand& c) {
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

void PipelineStateDumpLayer::Post(ID3D12DeviceCopyDescriptorsSimpleCommand& c) {
  m_DescriptorService.CopyDescriptors(c);
}

void PipelineStateDumpLayer::Post(ID3D12DeviceCopyDescriptorsCommand& c) {
  m_DescriptorService.CopyDescriptors(c);
}

// A command list is created open, with its initial pipeline state set.
void PipelineStateDumpLayer::Post(ID3D12DeviceCreateCommandListCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  m_InstrumentationService.CreateCommandList(c);
  SetInitialPipelineState(c.m_ppCommandList.Key, c.m_pInitialState.Key);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListResetCommand& c) {
  if (c.m_Result.Value != S_OK) {
    return;
  }
  m_ComputePipelineStates.erase(c.m_Object.Key);
  m_GraphicsPipelineStates.erase(c.m_Object.Key);
  m_InstrumentationService.Reset(c);
  SetInitialPipelineState(c.m_Object.Key, c.m_pInitialState.Key);
}

void PipelineStateDumpLayer::SetInitialPipelineState(ObjectKey commandListKey,
                                                     ObjectKey pipelineStateKey) {
  if (pipelineStateKey) {
    SetPipelineStateDesc(commandListKey, pipelineStateKey);
  }
}

void PipelineStateDumpLayer::SetPipelineStateDesc(ObjectKey commandListKey,
                                                  ObjectKey pipelineStateKey) {
  if (auto it = m_GraphicsPipelineStateDescs.find(pipelineStateKey);
      it != m_GraphicsPipelineStateDescs.end()) {
    GetGraphicsState(commandListKey)->SetStateDesc(pipelineStateKey, it->second.get());
    return;
  }
  if (auto it = m_ComputePipelineStateDescs.find(pipelineStateKey);
      it != m_ComputePipelineStateDescs.end()) {
    GetComputeState(commandListKey)->SetStateDesc(pipelineStateKey, it->second.get());
    return;
  }
  if (auto it = m_IntelComputePipelineStateDescs.find(pipelineStateKey);
      it != m_IntelComputePipelineStateDescs.end()) {
    GetComputeState(commandListKey)->SetStateDesc(pipelineStateKey, it->second.get());
    return;
  }
  if (auto it = m_PipelineStateDescs.find(pipelineStateKey); it != m_PipelineStateDescs.end()) {
    GetComputeState(commandListKey)->SetStateDesc(pipelineStateKey, it->second.get());
    GetGraphicsState(commandListKey)->SetStateDesc(pipelineStateKey, it->second.get());
    return;
  }
  // Untracked pipeline state: drop the previous descriptors and reflection so the dump
  // falls back to all bindings.
  GetGraphicsState(commandListKey)->ClearStateDesc(pipelineStateKey);
  GetComputeState(commandListKey)->ClearStateDesc(pipelineStateKey);
}

// The pipeline state, root signatures and bindings set so far are lost. Instrumented commands
// rely on the tracked ones, as they set them again.
void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListClearStateCommand& c) {
  GetGraphicsState(c.m_Object.Key)->Reset();
  GetComputeState(c.m_Object.Key)->Reset();
  m_InstrumentationService.ClearState(c);
  SetInitialPipelineState(c.m_Object.Key, c.m_pPipelineState.Key);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListSetPipelineStateCommand& c) {
  m_InstrumentationService.SetPipelineState(c);

  if (c.m_pPipelineState.Key) {
    SetPipelineStateDesc(c.m_Object.Key, c.m_pPipelineState.Key);
  }
}

// Instrumented shaders are set before the calls and the pipeline is set back after them.
void PipelineStateDumpLayer::Pre(ID3D12GraphicsCommandListDrawInstancedCommand& c) {
  if (!c.Skip && m_CommandKeys.Contains(c.Key)) {
    m_InstrumentationService.BeginDraw(c.m_Object.Value, c.m_Object.Key,
                                       *GetGraphicsState(c.m_Object.Key),
                                       *GetComputeState(c.m_Object.Key));
  }
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListDrawInstancedCommand& c) {
  if (m_CommandKeys.Contains(c.Key)) {
    GraphicsPipelineState* state = GetGraphicsState(c.m_Object.Key);
    std::shared_ptr<ShaderAccesses> accesses =
        m_InstrumentationService.End(c.m_Object.Value, c.m_Object.Key);
    m_GraphicsPipelineStates[c.m_Object.Key].emplace_back(new GraphicsPipelineState(*state));
    state->DrawInstanced(c);
    state->SetShaderAccesses(std::move(accesses));
  }
}

void PipelineStateDumpLayer::Pre(ID3D12GraphicsCommandListDrawIndexedInstancedCommand& c) {
  if (!c.Skip && m_CommandKeys.Contains(c.Key)) {
    m_InstrumentationService.BeginDraw(c.m_Object.Value, c.m_Object.Key,
                                       *GetGraphicsState(c.m_Object.Key),
                                       *GetComputeState(c.m_Object.Key));
  }
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListDrawIndexedInstancedCommand& c) {
  if (m_CommandKeys.Contains(c.Key)) {
    GraphicsPipelineState* state = GetGraphicsState(c.m_Object.Key);
    std::shared_ptr<ShaderAccesses> accesses =
        m_InstrumentationService.End(c.m_Object.Value, c.m_Object.Key);
    m_GraphicsPipelineStates[c.m_Object.Key].emplace_back(new GraphicsPipelineState(*state));
    state->DrawIndexedInstanced(c);
    state->SetShaderAccesses(std::move(accesses));
  }
}

void PipelineStateDumpLayer::Pre(ID3D12GraphicsCommandListDispatchCommand& c) {
  if (!c.Skip && m_CommandKeys.Contains(c.Key)) {
    m_InstrumentationService.BeginDispatch(c.m_Object.Value, c.m_Object.Key,
                                           *GetComputeState(c.m_Object.Key));
  }
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListDispatchCommand& c) {
  if (m_CommandKeys.Contains(c.Key)) {
    ComputePipelineState* state = GetComputeState(c.m_Object.Key);
    std::shared_ptr<ShaderAccesses> accesses =
        m_InstrumentationService.End(c.m_Object.Value, c.m_Object.Key);
    m_ComputePipelineStates[c.m_Object.Key].emplace_back(new ComputePipelineState(*state));
    state->Dispatch(c);
    state->SetShaderAccesses(std::move(accesses));
  }
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList4SetPipelineState1Command& c) {
  m_InstrumentationService.SetPipelineState1(c);

  ComputePipelineState* computeState = GetComputeState(c.m_Object.Key);
  computeState->SetStateObject(c.m_pStateObject.Key,
                               m_StateObjectTracker.GetStateObject(c.m_pStateObject.Key));
}

// Handled before the call, as the GPU patch layer replaces the shader tables of the command.
void PipelineStateDumpLayer::Pre(ID3D12GraphicsCommandList4DispatchRaysCommand& c) {
  if (c.Skip || !m_CommandKeys.Contains(c.Key) || !c.m_pDesc.Value) {
    return;
  }
  const D3D12_DISPATCH_RAYS_DESC& desc = *c.m_pDesc.Value;
  ID3D12GraphicsCommandList* commandList = c.m_Object.Value;
  const char* commandName = "DispatchRays";

  DispatchRaysState dispatchRays{};
  dispatchRays.Key = c.Key;
  dispatchRays.Width = desc.Width;
  dispatchRays.Height = desc.Height;
  dispatchRays.Depth = desc.Depth;
  dispatchRays.RayGenerationShaderRecord = StageShaderTable(
      commandList, c.Key, commandName, "ray generation shader record",
      desc.RayGenerationShaderRecord.StartAddress, desc.RayGenerationShaderRecord.SizeInBytes,
      desc.RayGenerationShaderRecord.SizeInBytes, c.m_pDesc.RayGenerationShaderRecordKey,
      c.m_pDesc.RayGenerationShaderRecordOffset);
  dispatchRays.MissShaderTable = StageShaderTable(
      commandList, c.Key, commandName, "miss shader table", desc.MissShaderTable.StartAddress,
      desc.MissShaderTable.SizeInBytes, desc.MissShaderTable.StrideInBytes,
      c.m_pDesc.MissShaderTableKey, c.m_pDesc.MissShaderTableOffset);
  dispatchRays.HitGroupTable = StageShaderTable(
      commandList, c.Key, commandName, "hit group table", desc.HitGroupTable.StartAddress,
      desc.HitGroupTable.SizeInBytes, desc.HitGroupTable.StrideInBytes, c.m_pDesc.HitGroupTableKey,
      c.m_pDesc.HitGroupTableOffset);
  dispatchRays.CallableShaderTable =
      StageShaderTable(commandList, c.Key, commandName, "callable shader table",
                       desc.CallableShaderTable.StartAddress, desc.CallableShaderTable.SizeInBytes,
                       desc.CallableShaderTable.StrideInBytes, c.m_pDesc.CallableShaderTableKey,
                       c.m_pDesc.CallableShaderTableOffset);
  dispatchRays.GpuAddressService = &m_GpuAddressService;
  dispatchRays.DescriptorHandleService = &m_DescriptorHandleService;
  dispatchRays.StateObjects = &m_StateObjectTracker;
  dispatchRays.RootSignatures = &m_RootSignatures;

  ComputePipelineState* state = GetComputeState(c.m_Object.Key);
  m_ComputePipelineStates[c.m_Object.Key].emplace_back(new ComputePipelineState(*state));
  state->DispatchRays(dispatchRays);

  // The shaders are instrumented once the layers handled after this one replace the shader
  // tables by the copies patched for the replay.
  m_InstrumentationService.DeferDispatchRays(c.m_Object.Value, c.m_Object.Key, c.Key, *state, desc);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList4DispatchRaysCommand& c) {
  m_InstrumentationService.End(c.m_Object.Value, c.m_Object.Key);
}

ShaderTable PipelineStateDumpLayer::StageShaderTable(ID3D12GraphicsCommandList* commandList,
                                                     CommandKey key,
                                                     const char* commandName,
                                                     const char* name,
                                                     D3D12_GPU_VIRTUAL_ADDRESS startAddress,
                                                     UINT64 sizeInBytes,
                                                     UINT64 strideInBytes,
                                                     ObjectKey bufferKey,
                                                     UINT64 bufferOffset) {
  ShaderTable table{};
  table.StartAddress = startAddress;
  table.BufferKey = bufferKey;
  table.BufferOffset = bufferOffset;
  table.SizeInBytes = sizeInBytes;
  table.StrideInBytes = strideInBytes;

  if (!startAddress) {
    return table;
  }
  CapturePlayerGpuAddressService::ResourceInfo* info =
      m_GpuAddressService.GetResourceInfoByCaptureAddress(startAddress);
  if (info && !table.BufferKey) {
    table.BufferKey = info->Key;
    table.BufferOffset = startAddress - info->CaptureStart;
  }
  if (!sizeInBytes || !commandList) {
    // Nothing to read back, also when the stream is replayed without execution.
    return table;
  }
  if (!info || !info->Resource || !m_BufferKeys.contains(info->Key)) {
    LOG_WARNING << "PipelineStateDump: unknown buffer of " << name << " of " << commandName
                << " call " << keyToStr(key) << ", shader records not dumped";
    return table;
  }

  D3D12_RESOURCE_STATES expectedState = D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE;
  if (info->Resource->GetDesc().Flags & D3D12_RESOURCE_FLAG_DENY_SHADER_RESOURCE) {
    expectedState = D3D12_RESOURCE_STATE_COMMON;
  }
  BarrierState bufferState =
      GetAdjustedCurrentState(m_ResourceStateTracker, m_GpuAddressService, commandList,
                              startAddress, info->Resource, info->Key, expectedState);
  table.Content = m_BufferReadback.StageShaderTable(
      commandList, info->Resource, startAddress - info->CaptureStart, sizeInBytes, bufferState);
  if (!table.Content) {
    LOG_WARNING << "PipelineStateDump: buffer range of " << name << " of " << commandName
                << " call " << keyToStr(key) << " is not supported, shader records not dumped";
  }
  return table;
}

DispatchRaysState PipelineStateDumpLayer::StageExecuteIndirectDispatchRays(
    ID3D12GraphicsCommandListExecuteIndirectCommand& c, const D3D12_DISPATCH_RAYS_DESC* desc) {
  DispatchRaysState dispatchRays{};
  dispatchRays.Key = c.Key;
  dispatchRays.GpuAddressService = &m_GpuAddressService;
  dispatchRays.DescriptorHandleService = &m_DescriptorHandleService;
  dispatchRays.StateObjects = &m_StateObjectTracker;
  dispatchRays.RootSignatures = &m_RootSignatures;
  if (!desc) {
    dispatchRays.ShaderTablesAvailable = false;
    return dispatchRays;
  }
  ID3D12GraphicsCommandList* commandList = c.m_Object.Value;
  const char* commandName = "ExecuteIndirect";

  dispatchRays.Width = desc->Width;
  dispatchRays.Height = desc->Height;
  dispatchRays.Depth = desc->Depth;
  dispatchRays.RayGenerationShaderRecord = StageShaderTable(
      commandList, c.Key, commandName, "ray generation shader record",
      desc->RayGenerationShaderRecord.StartAddress, desc->RayGenerationShaderRecord.SizeInBytes,
      desc->RayGenerationShaderRecord.SizeInBytes);
  dispatchRays.MissShaderTable = StageShaderTable(
      commandList, c.Key, commandName, "miss shader table", desc->MissShaderTable.StartAddress,
      desc->MissShaderTable.SizeInBytes, desc->MissShaderTable.StrideInBytes);
  dispatchRays.HitGroupTable = StageShaderTable(
      commandList, c.Key, commandName, "hit group table", desc->HitGroupTable.StartAddress,
      desc->HitGroupTable.SizeInBytes, desc->HitGroupTable.StrideInBytes);
  dispatchRays.CallableShaderTable = StageShaderTable(
      commandList, c.Key, commandName, "callable shader table",
      desc->CallableShaderTable.StartAddress, desc->CallableShaderTable.SizeInBytes,
      desc->CallableShaderTable.StrideInBytes);
  return dispatchRays;
}

// Handled before the call, as the GPU patch layer replaces the argument buffer of the command.
void PipelineStateDumpLayer::Pre(ID3D12GraphicsCommandListExecuteIndirectCommand& c) {
  if (c.Skip || !m_CommandKeys.Contains(c.Key)) {
    return;
  }
  auto it = m_CommandSignatures.find(c.m_pCommandSignature.Key);
  if (it == m_CommandSignatures.end()) {
    LOG_WARNING << "PipelineStateDump: unknown command signature O"
                << keyToStr(c.m_pCommandSignature.Key) << " of ExecuteIndirect call "
                << keyToStr(c.Key);
    return;
  }
  const ExecuteIndirectCommandSignature& commandSignature = it->second;
  const D3D12_COMMAND_SIGNATURE_DESC& desc = *commandSignature.Desc->Value;

  bool graphics = false;
  bool compute = false;
  bool raytracing = false;
  for (unsigned i = 0; i < desc.NumArgumentDescs; ++i) {
    switch (desc.pArgumentDescs[i].Type) {
    case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW:
    case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED:
    case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH:
      graphics = true;
      break;
    case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH:
      compute = true;
      break;
    case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS:
      raytracing = true;
      break;
    default:
      break;
    }
  }
  if (!graphics && !compute && !raytracing) {
    LOG_WARNING << "PipelineStateDump: ExecuteIndirect call " << keyToStr(c.Key)
                << " is neither a draw nor a dispatch, pipeline state not dumped";
    return;
  }

  // The arguments of DispatchRays are in the argument buffer, the ones recorded along with the
  // stream tell which shader tables to read back.
  const D3D12_DISPATCH_RAYS_DESC* dispatchRaysDesc{};
  if (raytracing) {
    auto itDispatchRays = m_ExecuteIndirectDispatchRays.find(c.Key);
    if (itDispatchRays != m_ExecuteIndirectDispatchRays.end()) {
      dispatchRaysDesc = &itDispatchRays->second;
    } else {
      LOG_WARNING << "PipelineStateDump: DispatchRays arguments of ExecuteIndirect call "
                  << keyToStr(c.Key)
                  << " not found in executeIndirectRaytracing.txt of the stream, shader tables "
                     "not dumped";
    }
  }

  ExecuteIndirectState executeIndirect{};
  executeIndirect.Key = c.Key;
  executeIndirect.CommandSignature = &commandSignature;
  executeIndirect.MaxCommandCount = c.m_MaxCommandCount.Value;
  executeIndirect.ArgumentBufferKey = c.m_pArgumentBuffer.Key;
  executeIndirect.ArgumentBufferOffset = c.m_ArgumentBufferOffset.Value;
  executeIndirect.CountBufferKey = c.m_pCountBuffer.Key;
  executeIndirect.CountBufferOffset = c.m_CountBufferOffset.Value;
  executeIndirect.Arguments = StageExecuteIndirectArguments(c, desc.ByteStride);
  if (dispatchRaysDesc) {
    executeIndirect.DispatchRays = *dispatchRaysDesc;
  }
  executeIndirect.GpuAddressService = &m_GpuAddressService;

  // The shaders are instrumented once the layers handled after this one are done with the
  // command. The GPU patch layer replaces the argument buffer and the shader tables by the copies
  // patched for the replay, which it sets its own pipeline state to do.
  if (graphics) {
    GraphicsPipelineState* state = GetGraphicsState(c.m_Object.Key);
    m_GraphicsPipelineStates[c.m_Object.Key].emplace_back(new GraphicsPipelineState(*state));
    state->ExecuteIndirect(executeIndirect);
    m_InstrumentationService.DeferExecuteIndirect(c.m_Object.Value, c.m_Object.Key, c.Key,
                                                  commandSignature, *state,
                                                  *GetComputeState(c.m_Object.Key));
  } else if (raytracing) {
    ComputePipelineState* state = GetComputeState(c.m_Object.Key);
    m_ComputePipelineStates[c.m_Object.Key].emplace_back(new ComputePipelineState(*state));
    state->ExecuteIndirect(executeIndirect);
    state->DispatchRays(StageExecuteIndirectDispatchRays(c, dispatchRaysDesc));
    m_InstrumentationService.DeferExecuteIndirectDispatchRays(
        c.m_Object.Value, c.m_Object.Key, c.Key, commandSignature, *state, dispatchRaysDesc);
  } else {
    ComputePipelineState* state = GetComputeState(c.m_Object.Key);
    m_ComputePipelineStates[c.m_Object.Key].emplace_back(new ComputePipelineState(*state));
    state->ExecuteIndirect(executeIndirect);
    m_InstrumentationService.DeferExecuteIndirect(c.m_Object.Value, c.m_Object.Key, c.Key,
                                                  commandSignature, *state);
  }
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListExecuteIndirectCommand& c) {
  // The command resets what its arguments set. Root arguments are set back accordingly, as
  // setting back the ones the command is recorded with would undo it.
  const PipelineBindingState* bindings{};
  auto it = m_CommandSignatures.find(c.m_pCommandSignature.Key);
  if (!c.Skip && it != m_CommandSignatures.end()) {
    const D3D12_COMMAND_SIGNATURE_DESC& desc = *it->second.Desc->Value;
    if (IsGraphicsCommandSignature(desc)) {
      GraphicsPipelineState* state = GetGraphicsState(c.m_Object.Key);
      state->ResetIndirectArguments(desc);
      bindings = &state->GetBindingState();
    } else {
      ComputePipelineState* state = GetComputeState(c.m_Object.Key);
      state->ResetIndirectArguments(desc);
      bindings = &state->GetBindingState();
    }
  }
  m_InstrumentationService.EndExecuteIndirect(c, bindings);
}

std::shared_ptr<ExecuteIndirectArguments> PipelineStateDumpLayer::StageExecuteIndirectArguments(
    ID3D12GraphicsCommandListExecuteIndirectCommand& c, unsigned byteStride) {
  ID3D12GraphicsCommandList* commandList = c.m_Object.Value;
  ID3D12Resource* argumentBuffer = c.m_pArgumentBuffer.Value;
  ID3D12Resource* countBuffer = c.m_pCountBuffer.Value;
  if (!commandList || !argumentBuffer) {
    // Nothing to read back when the stream is replayed without execution.
    return {};
  }
  if (commandList->GetType() == D3D12_COMMAND_LIST_TYPE_BUNDLE) {
    LOG_WARNING << "PipelineStateDump: arguments of ExecuteIndirect call " << keyToStr(c.Key)
                << " can't be read back in a bundle";
    return {};
  }
  if (!m_BufferKeys.contains(c.m_pArgumentBuffer.Key) ||
      (countBuffer && !m_BufferKeys.contains(c.m_pCountBuffer.Key))) {
    LOG_WARNING << "PipelineStateDump: unknown argument or count buffer of ExecuteIndirect call "
                << keyToStr(c.Key) << ", arguments not dumped";
    return {};
  }

  BarrierState argumentBufferState =
      GetAdjustedCurrentState(m_ResourceStateTracker, m_GpuAddressService, commandList,
                              argumentBuffer, c.m_ArgumentBufferOffset.Value,
                              c.m_pArgumentBuffer.Key, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
  BarrierState countBufferState{};
  if (countBuffer) {
    countBufferState = GetAdjustedCurrentState(
        m_ResourceStateTracker, m_GpuAddressService, commandList, countBuffer,
        c.m_CountBufferOffset.Value, c.m_pCountBuffer.Key, D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT);
  }

  std::shared_ptr<ExecuteIndirectArguments> arguments = m_BufferReadback.StageArguments(
      commandList, byteStride, c.m_MaxCommandCount.Value, argumentBuffer,
      c.m_ArgumentBufferOffset.Value, argumentBufferState, countBuffer, c.m_CountBufferOffset.Value,
      countBufferState);
  if (!arguments) {
    LOG_WARNING << "PipelineStateDump: argument or count buffer range of ExecuteIndirect call "
                << keyToStr(c.Key) << " is not supported, arguments not dumped";
  }
  return arguments;
}

void PipelineStateDumpLayer::Post(ID3D12CommandQueueExecuteCommandListsCommand& c) {
  if (!c.Skip && c.m_Object.Value) {
    m_ResourceStateTracker.ExecuteCommandLists(
        reinterpret_cast<ID3D12GraphicsCommandList**>(c.m_ppCommandLists.Value),
        c.m_NumCommandLists.Value);
    m_BufferReadback.ExecuteCommandLists(c.Key, c.m_Object.Key, c.m_Object.Value,
                                         c.m_ppCommandLists.Value, c.m_NumCommandLists.Value);
  }

  std::unique_ptr<PipelineStatesDump> dump;
  for (unsigned i = 0; i < c.m_NumCommandLists.Value; ++i) {
    ObjectKey commandListKey = c.m_ppCommandLists.Keys[i];
    // The last state is the working one with no draw or dispatch recorded.
    auto itCompute = m_ComputePipelineStates.find(commandListKey);
    if (itCompute != m_ComputePipelineStates.end() && itCompute->second.size() > 1) {
      if (!dump) {
        dump = std::make_unique<PipelineStatesDump>();
      }
      for (size_t s = 0; s + 1 < itCompute->second.size(); ++s) {
        dump->ComputeStates.emplace_back(
            std::make_unique<ComputePipelineState>(*itCompute->second[s]));
      }
    }
    auto itGraphics = m_GraphicsPipelineStates.find(commandListKey);
    if (itGraphics != m_GraphicsPipelineStates.end() && itGraphics->second.size() > 1) {
      if (!dump) {
        dump = std::make_unique<PipelineStatesDump>();
      }
      for (size_t s = 0; s + 1 < itGraphics->second.size(); ++s) {
        dump->GraphicsStates.emplace_back(
            std::make_unique<GraphicsPipelineState>(*itGraphics->second[s]));
      }
    }
  }
  if (!dump) {
    return;
  }
  m_GpuExecutionTracker.Execute(c.Key, c.m_Object.Key, dump.release());
  DumpReadyStates();
}

void PipelineStateDumpLayer::Post(ID3D12CommandQueueWaitCommand& c) {
  m_GpuExecutionTracker.CommandQueueWait(c.Key, c.m_Object.Key, c.m_pFence.Key, c.m_Value.Value);
  m_BufferReadback.CommandQueueWait(c.Key, c.m_Object.Key, c.m_pFence.Key, c.m_Value.Value);
}

void PipelineStateDumpLayer::Post(ID3D12CommandQueueSignalCommand& c) {
  m_GpuExecutionTracker.CommandQueueSignal(c.Key, c.m_Object.Key, c.m_pFence.Key, c.m_Value.Value);
  m_BufferReadback.CommandQueueSignal(c.Key, c.m_Object.Key, c.m_pFence.Key, c.m_Value.Value);
  DumpReadyStates();
}

void PipelineStateDumpLayer::Post(ID3D12FenceSignalCommand& c) {
  m_GpuExecutionTracker.FenceSignal(c.Key, c.m_Object.Key, c.m_Value.Value);
  m_BufferReadback.FenceSignal(c.Key, c.m_Object.Key, c.m_Value.Value);
  DumpReadyStates();
}

void PipelineStateDumpLayer::Post(ID3D12DeviceCreateFenceCommand& c) {
  m_GpuExecutionTracker.FenceSignal(c.Key, c.m_ppFence.Key, c.m_InitialValue.Value);
  m_BufferReadback.FenceSignal(c.Key, c.m_ppFence.Key, c.m_InitialValue.Value);
  DumpReadyStates();
}

void PipelineStateDumpLayer::Post(ID3D12Device3EnqueueMakeResidentCommand& c) {
  m_GpuExecutionTracker.FenceSignal(c.Key, c.m_pFenceToSignal.Key, c.m_FenceValueToSignal.Value);
  m_BufferReadback.FenceSignal(c.Key, c.m_pFenceToSignal.Key, c.m_FenceValueToSignal.Value);
  DumpReadyStates();
}

void PipelineStateDumpLayer::Post(IDStorageQueueEnqueueSignalCommand& c) {
  m_GpuExecutionTracker.DirectStorageQueueSignal(c.Key, c.m_Object.Key, c.m_fence.Key,
                                                 c.m_value.Value);
  m_BufferReadback.DirectStorageQueueSignal(c.Key, c.m_Object.Key, c.m_fence.Key, c.m_value.Value);
}

void PipelineStateDumpLayer::Post(IDStorageQueue3EnqueueRequestsCommand& c) {
  m_GpuExecutionTracker.DirectStorageQueueWait(c.Key, c.m_Object.Key, c.m_fence.Key,
                                               c.m_value.Value);
  m_BufferReadback.DirectStorageQueueWait(c.Key, c.m_Object.Key, c.m_fence.Key, c.m_value.Value);
}

void PipelineStateDumpLayer::Post(IDStorageQueueSubmitCommand& c) {
  m_GpuExecutionTracker.DirectStorageQueueSubmit(c.m_Object.Key);
  m_BufferReadback.DirectStorageQueueSubmit(c.m_Object.Key);
  DumpReadyStates();
}

void PipelineStateDumpLayer::DumpReadyStates() {
  // The buffer readback tracks the same queue events, so the buffers of the states that got ready
  // are read back once this returns.
  m_BufferReadback.WaitUntilDumped();

  std::vector<GpuExecutionTracker::Executable*>& executables =
      m_GpuExecutionTracker.GetReadyExecutables();
  for (GpuExecutionTracker::Executable* executable : executables) {
    PipelineStatesDump* dump = static_cast<PipelineStatesDump*>(executable);
    for (auto& state : dump->ComputeStates) {
      state->DumpState(m_DumpDir);
    }
    for (auto& state : dump->GraphicsStates) {
      state->DumpState(m_DumpDir);
    }
    delete dump;
  }
  executables.clear();
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListSetDescriptorHeapsCommand& c) {
  m_InstrumentationService.SetDescriptorHeaps(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListSetPredicationCommand& c) {}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListIASetIndexBufferCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->IASetIndexBuffer(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListIASetVertexBuffersCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->IASetVertexBuffers(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListIASetPrimitiveTopologyCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->IASetPrimitiveTopology(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListOMSetBlendFactorCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->OMSetBlendFactor(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListOMSetRenderTargetsCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->OMSetRenderTargets(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListOMSetStencilRefCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->OMSetStencilRef(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListRSSetScissorRectsCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->RSSetScissorRects(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListRSSetViewportsCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->RSSetViewports(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListSOSetTargetsCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->SOSetTargets(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList4BeginRenderPassCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->BeginRenderPass(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList4EndRenderPassCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->EndRenderPass();
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList1OMSetDepthBoundsCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->OMSetDepthBounds(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList8OMSetFrontAndBackStencilRefCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->OMSetFrontAndBackStencilRef(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList9RSSetDepthBiasCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->RSSetDepthBias(c);
}

void PipelineStateDumpLayer::Post(
    ID3D12GraphicsCommandList9IASetIndexBufferStripCutValueCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->IASetIndexBufferStripCutValue(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList5RSSetShadingRateCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->RSSetShadingRate(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList5RSSetShadingRateImageCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->RSSetShadingRateImage(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList1SetSamplePositionsCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->SetSamplePositions(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandList1SetViewInstanceMaskCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->SetViewInstanceMask(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListSetGraphicsRootSignatureCommand& c) {
  m_InstrumentationService.SetGraphicsRootSignature(c);

  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  D3D12_ROOT_SIGNATURE_DESC2* desc{};
  if (c.m_pRootSignature.Key) {
    auto it = m_RootSignatures.find(c.m_pRootSignature.Key);
    GITS_ASSERT(it != m_RootSignatures.end());
    desc = it->second;
  }
  graphicsState->SetRootSignature(c.m_pRootSignature.Key, desc);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListSetGraphicsRoot32BitConstantCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->SetGraphicsRoot32BitConstant(c);
}

void PipelineStateDumpLayer::Post(
    ID3D12GraphicsCommandListSetGraphicsRoot32BitConstantsCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->SetGraphicsRoot32BitConstants(c);
}

void PipelineStateDumpLayer::Post(
    ID3D12GraphicsCommandListSetGraphicsRootConstantBufferViewCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->SetGraphicsRootConstantBufferView(c);
}

void PipelineStateDumpLayer::Post(
    ID3D12GraphicsCommandListSetGraphicsRootUnorderedAccessViewCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->SetGraphicsRootUnorderedAccessView(c);
}

void PipelineStateDumpLayer::Post(
    ID3D12GraphicsCommandListSetGraphicsRootShaderResourceViewCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->SetGraphicsRootShaderResourceView(c);
}

void PipelineStateDumpLayer::Post(
    ID3D12GraphicsCommandListSetGraphicsRootDescriptorTableCommand& c) {
  GraphicsPipelineState* graphicsState = GetGraphicsState(c.m_Object.Key);
  graphicsState->SetGraphicsRootDescriptorTable(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListSetComputeRootSignatureCommand& c) {
  m_InstrumentationService.SetComputeRootSignature(c);

  ComputePipelineState* computeState = GetComputeState(c.m_Object.Key);
  D3D12_ROOT_SIGNATURE_DESC2* desc{};
  if (c.m_pRootSignature.Key) {
    auto it = m_RootSignatures.find(c.m_pRootSignature.Key);
    GITS_ASSERT(it != m_RootSignatures.end());
    desc = it->second;
  }
  computeState->SetRootSignature(c.m_pRootSignature.Key, desc);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListSetComputeRoot32BitConstantCommand& c) {
  ComputePipelineState* computeState = GetComputeState(c.m_Object.Key);
  computeState->SetComputeRoot32BitConstant(c);
}

void PipelineStateDumpLayer::Post(ID3D12GraphicsCommandListSetComputeRoot32BitConstantsCommand& c) {
  ComputePipelineState* computeState = GetComputeState(c.m_Object.Key);
  computeState->SetComputeRoot32BitConstants(c);
}

void PipelineStateDumpLayer::Post(
    ID3D12GraphicsCommandListSetComputeRootConstantBufferViewCommand& c) {
  ComputePipelineState* computeState = GetComputeState(c.m_Object.Key);
  computeState->SetComputeRootConstantBufferView(c);
}

void PipelineStateDumpLayer::Post(
    ID3D12GraphicsCommandListSetComputeRootUnorderedAccessViewCommand& c) {
  ComputePipelineState* computeState = GetComputeState(c.m_Object.Key);
  computeState->SetComputeRootUnorderedAccessView(c);
}

void PipelineStateDumpLayer::Post(
    ID3D12GraphicsCommandListSetComputeRootShaderResourceViewCommand& c) {
  ComputePipelineState* computeState = GetComputeState(c.m_Object.Key);
  computeState->SetComputeRootShaderResourceView(c);
}

void PipelineStateDumpLayer::Post(
    ID3D12GraphicsCommandListSetComputeRootDescriptorTableCommand& c) {
  ComputePipelineState* computeState = GetComputeState(c.m_Object.Key);
  computeState->SetComputeRootDescriptorTable(c);
}

} // namespace DirectX
} // namespace gits
