// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "graphicsPipelineState.h"
#include "arguments.h"
#include "pipelineStateStreamDescDump.h"
#include "shaderDump.h"
#include "to_string/toStr.h"
#include "to_string/enumToStrAuto.h"
#include "log.h"

namespace gits {
namespace DirectX {

namespace {

// A null handle binds nothing. A descriptor that isn't tracked is kept by its location only.
std::optional<DescriptorHeapTracker::Descriptor> GetBoundDescriptor(
    DescriptorHeapTracker& descriptorService, ObjectKey heapKey, unsigned heapIndex) {
  if (!heapKey) {
    return std::nullopt;
  }
  DescriptorHeapTracker::Descriptor* descriptor =
      descriptorService.GetDescriptor(heapKey, heapIndex);
  if (descriptor) {
    return *descriptor;
  }
  DescriptorHeapTracker::Descriptor untracked{};
  untracked.HeapKey = heapKey;
  untracked.DescriptorIndex = heapIndex;
  return untracked;
}

bool IsDumpFileOpen(const std::ofstream& stream, const std::wstring& dumpName) {
  if (stream.is_open()) {
    return true;
  }
  LOG_ERROR << "PipelineStateDump: cannot create " << std::filesystem::path(dumpName).string();
  return false;
}

} // namespace

GraphicsPipelineState::GraphicsPipelineState(DescriptorHeapTracker& descriptorService,
                                             bool dumpOnlyUsedBindings)
    : m_BindingState(descriptorService),
      m_DumpOnlyUsedBindings(dumpOnlyUsedBindings),
      m_DescriptorService(descriptorService) {}

void GraphicsPipelineState::Reset() {
  m_PipelineStateKey = ObjectKey{};
  m_StateDesc = nullptr;
  m_StateStreamDesc = nullptr;
  m_ShaderBindings.Reset();
  m_ShaderBindingsValid = false;
  m_ShaderBindingsFailed = false;
  m_RootSignatureKey = ObjectKey{};
  m_RootSignatureDesc = nullptr;
  m_BindingState.Reset();
  m_IndexBufferKey = ObjectKey{};
  m_IndexBufferOffset = 0;
  m_IndexBufferSize = 0;
  m_IndexBufferFormat = DXGI_FORMAT_UNKNOWN;
  m_IndexBufferStripCutValue.reset();
  m_VertexBuffers.fill(VertexBuffer{});
  m_StreamOutputBuffers.fill(StreamOutputBuffer{});
  m_RenderTargets.fill(std::nullopt);
  m_DepthStencil.reset();
  m_RenderPass.reset();
  m_PrimitiveTopology = D3D_PRIMITIVE_TOPOLOGY_UNDEFINED;
  m_BlendFactor.reset();
  m_StencilRef.reset();
  m_BackStencilRef.reset();
  m_ScissorRects.clear();
  m_Viewports.clear();
  m_DepthBounds.reset();
  m_DepthBias.reset();
  m_ShadingRate.reset();
  m_ShadingRateImageKey = ObjectKey{};
  m_SamplePositions.reset();
  m_ViewInstanceMask.reset();
  m_DrawInstanced.reset();
  m_DrawIndexedInstanced.reset();
  m_ExecuteIndirect.reset();
  m_ShaderAccesses.reset();
}

void GraphicsPipelineState::SetRootSignature(ObjectKey rootSignatureKey,
                                             D3D12_ROOT_SIGNATURE_DESC2* desc) {
  if (m_RootSignatureKey != rootSignatureKey) {
    m_RootSignatureKey = rootSignatureKey;
    m_RootSignatureDesc = desc;
    m_BindingState.Reset();
    m_BindingState.SetRootSignature(desc);
  }
}

void GraphicsPipelineState::IASetIndexBuffer(ID3D12GraphicsCommandListIASetIndexBufferCommand& c) {
  // No view unbinds the index buffer
  if (!c.m_pView.Value) {
    m_IndexBufferKey = ObjectKey{};
    m_IndexBufferOffset = 0;
    m_IndexBufferSize = 0;
    m_IndexBufferFormat = DXGI_FORMAT_UNKNOWN;
    return;
  }
  m_IndexBufferKey = c.m_pView.BufferLocationKey;
  m_IndexBufferOffset = c.m_pView.BufferLocationOffset;
  m_IndexBufferSize = c.m_pView.Value->SizeInBytes;
  m_IndexBufferFormat = c.m_pView.Value->Format;
}

void GraphicsPipelineState::IASetVertexBuffers(
    ID3D12GraphicsCommandListIASetVertexBuffersCommand& c) {
  for (unsigned i = 0; i < c.m_NumViews.Value; ++i) {
    const size_t slot = static_cast<size_t>(c.m_StartSlot.Value) + i;
    if (slot >= m_VertexBuffers.size()) {
      break;
    }
    VertexBuffer& vertexBuffer = m_VertexBuffers[slot];
    // No views unbind the vertex buffers of the slots
    if (!c.m_pViews.Value) {
      vertexBuffer = VertexBuffer{};
      continue;
    }
    vertexBuffer.Key = c.m_pViews.BufferLocationKeys[i];
    vertexBuffer.Offset = c.m_pViews.BufferLocationOffsets[i];
    vertexBuffer.Size = c.m_pViews.Value[i].SizeInBytes;
    vertexBuffer.Stride = c.m_pViews.Value[i].StrideInBytes;
  }
}

void GraphicsPipelineState::ResetIndirectArguments(
    const D3D12_COMMAND_SIGNATURE_DESC& commandSignature) {
  for (unsigned i = 0; i < commandSignature.NumArgumentDescs; ++i) {
    const D3D12_INDIRECT_ARGUMENT_DESC& argument = commandSignature.pArgumentDescs[i];
    if (argument.Type == D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW) {
      if (argument.VertexBuffer.Slot < m_VertexBuffers.size()) {
        m_VertexBuffers[argument.VertexBuffer.Slot] = VertexBuffer{};
      }
    } else if (argument.Type == D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW) {
      m_IndexBufferKey = ObjectKey{};
      m_IndexBufferOffset = 0;
      m_IndexBufferSize = 0;
      m_IndexBufferFormat = DXGI_FORMAT_UNKNOWN;
    }
  }
  m_BindingState.ResetIndirectArguments(commandSignature);
}

void GraphicsPipelineState::IASetPrimitiveTopology(
    ID3D12GraphicsCommandListIASetPrimitiveTopologyCommand& c) {
  m_PrimitiveTopology = c.m_PrimitiveTopology.Value;
}

void GraphicsPipelineState::OMSetBlendFactor(ID3D12GraphicsCommandListOMSetBlendFactorCommand& c) {
  m_BlendFactor = std::to_array(c.m_BlendFactor.Value);
}

void GraphicsPipelineState::OMSetRenderTargets(
    ID3D12GraphicsCommandListOMSetRenderTargetsCommand& c) {
  ObjectKey heapKey{};
  unsigned heapIndex{};
  for (unsigned i = 0; i < m_RenderTargets.size(); ++i) {
    if (i < c.m_NumRenderTargetDescriptors.Value && c.m_pRenderTargetDescriptors.Value) {
      // A single handle is the first one of a contiguous range of descriptors
      if (i == 0 || !c.m_RTsSingleHandleToDescriptorRange.Value) {
        heapKey = c.m_pRenderTargetDescriptors.InterfaceKeys[i];
        heapIndex = c.m_pRenderTargetDescriptors.Indexes[i];
      } else {
        ++heapIndex;
      }
      m_RenderTargets[i] = GetBoundDescriptor(m_DescriptorService, heapKey, heapIndex);
    } else {
      m_RenderTargets[i].reset();
    }
  }
  if (c.m_pDepthStencilDescriptor.Value) {
    m_DepthStencil =
        GetBoundDescriptor(m_DescriptorService, c.m_pDepthStencilDescriptor.InterfaceKeys[0],
                           c.m_pDepthStencilDescriptor.Indexes[0]);
  } else {
    m_DepthStencil.reset();
  }
}

void GraphicsPipelineState::OMSetStencilRef(ID3D12GraphicsCommandListOMSetStencilRefCommand& c) {
  m_StencilRef = c.m_StencilRef.Value;
  m_BackStencilRef.reset();
}

void GraphicsPipelineState::RSSetScissorRects(
    ID3D12GraphicsCommandListRSSetScissorRectsCommand& c) {
  m_ScissorRects.clear();
  if (!c.m_pRects.Value) {
    return;
  }
  for (unsigned i = 0; i < c.m_NumRects.Value; ++i) {
    m_ScissorRects.push_back(c.m_pRects.Value[i]);
  }
}

void GraphicsPipelineState::RSSetViewports(ID3D12GraphicsCommandListRSSetViewportsCommand& c) {
  m_Viewports.clear();
  if (!c.m_pViewports.Value) {
    return;
  }
  for (unsigned i = 0; i < c.m_NumViewports.Value; ++i) {
    m_Viewports.push_back(c.m_pViewports.Value[i]);
  }
}

void GraphicsPipelineState::SOSetTargets(ID3D12GraphicsCommandListSOSetTargetsCommand& c) {
  for (unsigned i = 0; i < c.m_NumViews.Value; ++i) {
    const size_t slot = static_cast<size_t>(c.m_StartSlot.Value) + i;
    if (slot >= m_StreamOutputBuffers.size()) {
      break;
    }
    StreamOutputBuffer& buffer = m_StreamOutputBuffers[slot];
    // No views unbind the stream output buffers of the slots
    if (!c.m_pViews.Value) {
      buffer = StreamOutputBuffer{};
      continue;
    }
    buffer.Key = c.m_pViews.BufferLocationKeys[i];
    buffer.Offset = c.m_pViews.BufferLocationOffsets[i];
    buffer.Size = c.m_pViews.Value[i].SizeInBytes;
    buffer.FilledSizeKey = c.m_pViews.BufferFilledSizeLocationKeys[i];
    buffer.FilledSizeOffset = c.m_pViews.BufferFilledSizeLocationOffsets[i];
  }
}

void GraphicsPipelineState::BeginRenderPass(ID3D12GraphicsCommandList4BeginRenderPassCommand& c) {
  RenderPass renderPass{};
  renderPass.Flags = c.m_Flags.Value;
  for (unsigned i = 0; i < m_RenderTargets.size(); ++i) {
    if (i < c.m_NumRenderTargets.Value && c.m_pRenderTargets.Value) {
      const D3D12_RENDER_PASS_RENDER_TARGET_DESC& renderTarget = c.m_pRenderTargets.Value[i];
      m_RenderTargets[i] =
          GetBoundDescriptor(m_DescriptorService, c.m_pRenderTargets.DescriptorKeys[i],
                             c.m_pRenderTargets.DescriptorIndexes[i]);
      renderPass.RenderTargets[i].Beginning = renderTarget.BeginningAccess.Type;
      renderPass.RenderTargets[i].Ending = renderTarget.EndingAccess.Type;
    } else {
      m_RenderTargets[i].reset();
    }
  }
  if (c.m_pDepthStencil.Value) {
    const D3D12_RENDER_PASS_DEPTH_STENCIL_DESC& depthStencil = *c.m_pDepthStencil.Value;
    m_DepthStencil = GetBoundDescriptor(m_DescriptorService, c.m_pDepthStencil.DescriptorKey,
                                        c.m_pDepthStencil.DescriptorIndex);
    renderPass.Depth.Beginning = depthStencil.DepthBeginningAccess.Type;
    renderPass.Depth.Ending = depthStencil.DepthEndingAccess.Type;
    renderPass.Stencil.Beginning = depthStencil.StencilBeginningAccess.Type;
    renderPass.Stencil.Ending = depthStencil.StencilEndingAccess.Type;
  } else {
    m_DepthStencil.reset();
  }
  m_RenderPass = renderPass;
}

void GraphicsPipelineState::EndRenderPass() {
  m_RenderPass.reset();
  m_RenderTargets.fill(std::nullopt);
  m_DepthStencil.reset();
}

void GraphicsPipelineState::OMSetDepthBounds(ID3D12GraphicsCommandList1OMSetDepthBoundsCommand& c) {
  m_DepthBounds = DepthBounds{c.m_Min.Value, c.m_Max.Value};
}

void GraphicsPipelineState::OMSetFrontAndBackStencilRef(
    ID3D12GraphicsCommandList8OMSetFrontAndBackStencilRefCommand& c) {
  m_StencilRef = c.m_FrontStencilRef.Value;
  m_BackStencilRef = c.m_BackStencilRef.Value;
}

void GraphicsPipelineState::RSSetDepthBias(ID3D12GraphicsCommandList9RSSetDepthBiasCommand& c) {
  DepthBiasState depthBias{};
  depthBias.Bias = c.m_DepthBias.Value;
  depthBias.Clamp = c.m_DepthBiasClamp.Value;
  depthBias.SlopeScaled = c.m_SlopeScaledDepthBias.Value;
  m_DepthBias = depthBias;
}

void GraphicsPipelineState::IASetIndexBufferStripCutValue(
    ID3D12GraphicsCommandList9IASetIndexBufferStripCutValueCommand& c) {
  m_IndexBufferStripCutValue = c.m_IBStripCutValue.Value;
}

void GraphicsPipelineState::RSSetShadingRate(ID3D12GraphicsCommandList5RSSetShadingRateCommand& c) {
  ShadingRate shadingRate{};
  shadingRate.Base = c.m_baseShadingRate.Value;
  // No combiners are the same as passthrough ones
  if (c.m_combiners.Value) {
    for (size_t i = 0; i < shadingRate.Combiners.size() && i < c.m_combiners.Size; ++i) {
      shadingRate.Combiners[i] = c.m_combiners.Value[i];
    }
  }
  m_ShadingRate = shadingRate;
}

void GraphicsPipelineState::RSSetShadingRateImage(
    ID3D12GraphicsCommandList5RSSetShadingRateImageCommand& c) {
  m_ShadingRateImageKey = c.m_shadingRateImage.Key;
}

void GraphicsPipelineState::SetSamplePositions(
    ID3D12GraphicsCommandList1SetSamplePositionsCommand& c) {
  // No sample positions set the default ones back
  if (!c.m_pSamplePositions.Value || !c.m_pSamplePositions.Size) {
    m_SamplePositions.reset();
    return;
  }
  SamplePositions samplePositions{};
  samplePositions.NumSamplesPerPixel = c.m_NumSamplesPerPixel.Value;
  samplePositions.NumPixels = c.m_NumPixels.Value;
  samplePositions.Positions.assign(c.m_pSamplePositions.Value,
                                   c.m_pSamplePositions.Value + c.m_pSamplePositions.Size);
  m_SamplePositions = std::move(samplePositions);
}

void GraphicsPipelineState::SetViewInstanceMask(
    ID3D12GraphicsCommandList1SetViewInstanceMaskCommand& c) {
  m_ViewInstanceMask = c.m_Mask.Value;
}

const PipelineShaderBindings* GraphicsPipelineState::GetShaderBindings() {
  if (!m_DumpOnlyUsedBindings) {
    return nullptr;
  }
  if (!m_ShaderBindingsValid) {
    m_ShaderBindingsFailed = false;
    if (m_StateDesc && m_StateDesc->Value) {
      m_ShaderBindings.SetGraphicsPipeline(*m_StateDesc->Value);
    } else if (m_StateStreamDesc && m_StateStreamDesc->Value) {
      m_ShaderBindingsFailed = !m_ShaderBindings.SetPipelineStream(*m_StateStreamDesc->Value);
    } else {
      return nullptr;
    }
    m_ShaderBindingsValid = true;
  }
  return m_ShaderBindingsFailed ? nullptr : &m_ShaderBindings;
}

void GraphicsPipelineState::SetGraphicsRoot32BitConstant(
    ID3D12GraphicsCommandListSetGraphicsRoot32BitConstantCommand& c) {
  m_BindingState.SetConstant(c.m_RootParameterIndex.Value, c.m_SrcData.Value,
                             c.m_DestOffsetIn32BitValues.Value);
}

void GraphicsPipelineState::SetGraphicsRoot32BitConstants(
    ID3D12GraphicsCommandListSetGraphicsRoot32BitConstantsCommand& c) {
  m_BindingState.SetConstants(c.m_RootParameterIndex.Value,
                              static_cast<unsigned*>(c.m_pSrcData.Value),
                              c.m_DestOffsetIn32BitValues.Value, c.m_Num32BitValuesToSet.Value);
}

void GraphicsPipelineState::SetGraphicsRootConstantBufferView(
    ID3D12GraphicsCommandListSetGraphicsRootConstantBufferViewCommand& c) {
  m_BindingState.SetConstantBufferView(c.m_RootParameterIndex.Value,
                                       c.m_BufferLocation.InterfaceKey, c.m_BufferLocation.Offset,
                                       c.m_BufferLocation.Value);
}

void GraphicsPipelineState::SetGraphicsRootUnorderedAccessView(
    ID3D12GraphicsCommandListSetGraphicsRootUnorderedAccessViewCommand& c) {
  m_BindingState.SetUnorderedAccessView(c.m_RootParameterIndex.Value,
                                        c.m_BufferLocation.InterfaceKey, c.m_BufferLocation.Offset,
                                        c.m_BufferLocation.Value);
}

void GraphicsPipelineState::SetGraphicsRootShaderResourceView(
    ID3D12GraphicsCommandListSetGraphicsRootShaderResourceViewCommand& c) {
  m_BindingState.SetShaderResourceView(c.m_RootParameterIndex.Value,
                                       c.m_BufferLocation.InterfaceKey, c.m_BufferLocation.Offset,
                                       c.m_BufferLocation.Value);
}

void GraphicsPipelineState::SetGraphicsRootDescriptorTable(
    ID3D12GraphicsCommandListSetGraphicsRootDescriptorTableCommand& c) {
  m_BindingState.SetDescriptorTable(c.m_RootParameterIndex.Value, c.m_BaseDescriptor.InterfaceKey,
                                    c.m_BaseDescriptor.Index, c.m_BaseDescriptor.Value);
}

void GraphicsPipelineState::DrawInstanced(ID3D12GraphicsCommandListDrawInstancedCommand& c) {
  m_DrawInstanced.emplace(c.Key, c.m_VertexCountPerInstance.Value, c.m_InstanceCount.Value,
                          c.m_StartVertexLocation.Value, c.m_StartInstanceLocation.Value);
}

void GraphicsPipelineState::DrawIndexedInstanced(
    ID3D12GraphicsCommandListDrawIndexedInstancedCommand& c) {
  m_DrawIndexedInstanced.emplace(c.Key, c.m_IndexCountPerInstance.Value, c.m_InstanceCount.Value,
                                 c.m_StartIndexLocation.Value, c.m_BaseVertexLocation.Value,
                                 c.m_StartInstanceLocation.Value);
}

void GraphicsPipelineState::DumpState(const std::wstring& dumpDir) {
  if (m_DrawInstanced.has_value()) {
    std::wstring dumpName = dumpDir + L"/draw_" + keyToWStr(m_DrawInstanced->Key) + L".txt";
    std::ofstream stream(dumpName);
    if (!IsDumpFileOpen(stream, dumpName)) {
      return;
    }
    stream << m_DrawInstanced->Key << " DrawInstanced(" << m_DrawInstanced->VertexCountPerInstance
           << ", " << m_DrawInstanced->InstanceCount << ", " << m_DrawInstanced->StartVertexLocation
           << ", " << m_DrawInstanced->StartInstanceLocation << ")\n";
    DumpState(stream);
  } else if (m_DrawIndexedInstanced.has_value()) {
    std::wstring dumpName = dumpDir + L"/draw_" + keyToWStr(m_DrawIndexedInstanced->Key) + L".txt";
    std::ofstream stream(dumpName);
    if (!IsDumpFileOpen(stream, dumpName)) {
      return;
    }
    stream << m_DrawIndexedInstanced->Key << " DrawIndexedInstanced("
           << m_DrawIndexedInstanced->IndexCountPerInstance << ", "
           << m_DrawIndexedInstanced->InstanceCount << ", "
           << m_DrawIndexedInstanced->StartIndexLocation << ", "
           << m_DrawIndexedInstanced->BaseVertexLocation << ", "
           << m_DrawIndexedInstanced->StartInstanceLocation << ")\n";
    DumpState(stream);
  } else if (m_ExecuteIndirect.has_value()) {
    std::wstring dumpName =
        dumpDir + L"/execute_indirect_" + keyToWStr(m_ExecuteIndirect->Key) + L".txt";
    std::ofstream stream(dumpName);
    if (!IsDumpFileOpen(stream, dumpName)) {
      return;
    }
    DumpExecuteIndirect(stream, *m_ExecuteIndirect);
    DumpState(stream);
  }
}

void GraphicsPipelineState::DumpState(std::ofstream& stream) {
  stream << "\n";
  if (m_IndexBufferKey) {
    stream << "IndexBuffer O" << m_IndexBufferKey << " offset " << m_IndexBufferOffset << " size "
           << m_IndexBufferSize << " format " << toStr(m_IndexBufferFormat) << "\n";
  }
  for (unsigned i = 0; i < m_VertexBuffers.size(); ++i) {
    if (m_VertexBuffers[i].Key) {
      stream << "VertexBuffer[" << i << "] O" << m_VertexBuffers[i].Key << " offset "
             << m_VertexBuffers[i].Offset << " size " << m_VertexBuffers[i].Size << " stride "
             << m_VertexBuffers[i].Stride << "\n";
    }
  }
  for (unsigned i = 0; i < m_StreamOutputBuffers.size(); ++i) {
    const StreamOutputBuffer& buffer = m_StreamOutputBuffers[i];
    if (buffer.Key) {
      stream << "StreamOutputBuffer[" << i << "] O" << buffer.Key << " offset " << buffer.Offset
             << " size " << buffer.Size << " filled size O" << buffer.FilledSizeKey << " offset "
             << buffer.FilledSizeOffset << "\n";
    }
  }

  stream << "\n";
  if (m_RenderPass.has_value()) {
    stream << "RenderPass " << toStr(m_RenderPass->Flags) << "\n";
  }
  if (m_DepthStencil.has_value()) {
    stream << "DepthStencil O" << m_DepthStencil->ResourceKey << " descriptor O"
           << m_DepthStencil->HeapKey << " " << m_DepthStencil->DescriptorIndex << "\n";
    if (m_DepthStencil->IsDesc) {
      stream << "\t";
      DumpDepthStencilView(stream, m_DepthStencil->DepthStencilViewDesc);
      stream << "\n";
    }
    if (m_RenderPass.has_value()) {
      stream << "\tDepthAccess " << toStr(m_RenderPass->Depth.Beginning) << " "
             << toStr(m_RenderPass->Depth.Ending) << "\n";
      stream << "\tStencilAccess " << toStr(m_RenderPass->Stencil.Beginning) << " "
             << toStr(m_RenderPass->Stencil.Ending) << "\n";
    }
  }
  for (unsigned i = 0; i < m_RenderTargets.size(); ++i) {
    if (m_RenderTargets[i].has_value()) {
      stream << "RenderTarget[" << i << "] O" << m_RenderTargets[i]->ResourceKey << " descriptor O"
             << m_RenderTargets[i]->HeapKey << " " << m_RenderTargets[i]->DescriptorIndex << "\n";
      if (m_RenderTargets[i]->IsDesc) {
        stream << "\t";
        DumpRenderTargetView(stream, m_RenderTargets[i]->RenderTargetViewDesc);
        stream << "\n";
      }
      if (m_RenderPass.has_value()) {
        stream << "\tAccess " << toStr(m_RenderPass->RenderTargets[i].Beginning) << " "
               << toStr(m_RenderPass->RenderTargets[i].Ending) << "\n";
      }
    }
  }

  stream << "\n";
  m_BindingState.DumpState(
      stream, GetShaderBindings(), m_ShaderAccesses.get(),
      m_ExecuteIndirect.has_value() ? m_ExecuteIndirect->CommandSignature->Desc->Value : nullptr);

  stream << "\n";
  stream << "RootSignature O" << m_RootSignatureKey;
  if (m_RootSignatureDesc) {
    stream << " " << toStr(m_RootSignatureDesc->Flags);
  }
  stream << "\n";
  stream << "PrimitiveTopology " << toStr(m_PrimitiveTopology) << "\n";
  if (m_StencilRef.has_value()) {
    stream << "StencilRef " << m_StencilRef.value();
    if (m_BackStencilRef.has_value()) {
      stream << " back " << m_BackStencilRef.value();
    }
    stream << "\n";
  }
  if (m_BlendFactor.has_value()) {
    stream << "BlendFactor";
    for (float value : m_BlendFactor.value()) {
      stream << " " << value;
    }
    stream << "\n";
  }
  if (m_DepthBounds.has_value()) {
    stream << "DepthBounds " << m_DepthBounds->Min << " " << m_DepthBounds->Max << "\n";
  }
  if (m_DepthBias.has_value()) {
    stream << "DepthBias " << m_DepthBias->Bias << " clamp " << m_DepthBias->Clamp
           << " slope scaled " << m_DepthBias->SlopeScaled << "\n";
  }
  if (m_IndexBufferStripCutValue.has_value()) {
    stream << "IBStripCutValue " << toStr(m_IndexBufferStripCutValue.value()) << "\n";
  }
  if (m_ShadingRate.has_value()) {
    stream << "ShadingRate " << toStr(m_ShadingRate->Base) << " combiners";
    for (D3D12_SHADING_RATE_COMBINER combiner : m_ShadingRate->Combiners) {
      stream << " " << toStr(combiner);
    }
    stream << "\n";
  }
  if (m_ShadingRateImageKey) {
    stream << "ShadingRateImage O" << m_ShadingRateImageKey << "\n";
  }
  if (m_SamplePositions.has_value()) {
    stream << "SamplePositions samples per pixel " << m_SamplePositions->NumSamplesPerPixel
           << " pixels " << m_SamplePositions->NumPixels;
    for (D3D12_SAMPLE_POSITION position : m_SamplePositions->Positions) {
      stream << " {" << static_cast<int>(position.X) << ", " << static_cast<int>(position.Y) << "}";
    }
    stream << "\n";
  }
  if (m_ViewInstanceMask.has_value()) {
    stream << "ViewInstanceMask 0x" << std::hex << m_ViewInstanceMask.value() << std::dec << "\n";
  }
  if (!m_ScissorRects.empty()) {
    stream << "ScissorRects";
    for (D3D12_RECT rect : m_ScissorRects) {
      stream << " {" << rect.left << ", " << rect.top << ", " << rect.right << ", " << rect.bottom
             << "}";
    }
    stream << "\n";
  }
  if (!m_Viewports.empty()) {
    stream << "Viewports";
    for (D3D12_VIEWPORT v : m_Viewports) {
      stream << " {" << v.TopLeftX << ", " << v.TopLeftY << ", " << v.Width << ", " << v.Height
             << ", " << v.MinDepth << ", " << v.MaxDepth << "}";
    }
    stream << "\n";
  }

  stream << "\n";
  if (m_PipelineStateKey) {
    stream << "PipelineState O" << m_PipelineStateKey << "\n";
  }
  if (m_StateDesc) {
    DumpStateDesc(stream);
  } else if (m_StateStreamDesc) {
    DumpPipelineStateStreamDesc(*m_StateStreamDesc, stream);
  } else if (m_PipelineStateKey) {
    stream << "\tDescription not available\n";
  }
}

void GraphicsPipelineState::DumpStateDesc(std::ofstream& stream) {
  if (!m_StateDesc || !m_StateDesc->Value) {
    return;
  }
  const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc = *m_StateDesc->Value;

  stream << "D3D12_GRAPHICS_PIPELINE_STATE_DESC\n";
  stream << "\tRootSignature O" << m_StateDesc->RootSignatureKey << "\n";

  DumpShader(stream, "VS", desc.VS);
  DumpShader(stream, "PS", desc.PS);
  DumpShader(stream, "DS", desc.DS);
  DumpShader(stream, "HS", desc.HS);
  DumpShader(stream, "GS", desc.GS);

  stream << "\tStreamOutput\n";
  for (unsigned i = 0; i < desc.StreamOutput.NumEntries; ++i) {
    const D3D12_SO_DECLARATION_ENTRY& entry = desc.StreamOutput.pSODeclaration[i];
    stream << "\t\tEntry[" << i << "]\n";
    stream << "\t\t\tStream " << entry.Stream << "\n";
    stream << "\t\t\tSemanticName " << (entry.SemanticName ? entry.SemanticName : "") << "\n";
    stream << "\t\t\tSemanticIndex " << entry.SemanticIndex << "\n";
    stream << "\t\t\tStartComponent " << static_cast<unsigned>(entry.StartComponent) << "\n";
    stream << "\t\t\tComponentCount " << static_cast<unsigned>(entry.ComponentCount) << "\n";
    stream << "\t\t\tOutputSlot " << static_cast<unsigned>(entry.OutputSlot) << "\n";
  }
  stream << "\t\tBufferStrides " << desc.StreamOutput.NumStrides;
  for (unsigned i = 0; i < desc.StreamOutput.NumStrides; ++i) {
    stream << " " << desc.StreamOutput.pBufferStrides[i];
  }
  stream << "\n";
  stream << "\t\tRasterizedStream " << desc.StreamOutput.RasterizedStream << "\n";

  stream << "\tBlendState\n";
  stream << "\t\tAlphaToCoverageEnable "
         << (desc.BlendState.AlphaToCoverageEnable ? "TRUE" : "FALSE") << "\n";
  stream << "\t\tIndependentBlendEnable "
         << (desc.BlendState.IndependentBlendEnable ? "TRUE" : "FALSE") << "\n";
  for (unsigned i = 0; i < desc.NumRenderTargets; ++i) {
    const D3D12_RENDER_TARGET_BLEND_DESC& rt = desc.BlendState.RenderTarget[i];
    stream << "\t\tRenderTarget[" << i << "]\n";
    stream << "\t\t\tBlendEnable " << (rt.BlendEnable ? "TRUE" : "FALSE") << "\n";
    stream << "\t\t\tLogicOpEnable " << (rt.LogicOpEnable ? "TRUE" : "FALSE") << "\n";
    stream << "\t\t\tSrcBlend " << toStr(rt.SrcBlend) << "\n";
    stream << "\t\t\tDestBlend " << toStr(rt.DestBlend) << "\n";
    stream << "\t\t\tBlendOp " << toStr(rt.BlendOp) << "\n";
    stream << "\t\t\tSrcBlendAlpha " << toStr(rt.SrcBlendAlpha) << "\n";
    stream << "\t\t\tDestBlendAlpha " << toStr(rt.DestBlendAlpha) << "\n";
    stream << "\t\t\tBlendOpAlpha " << toStr(rt.BlendOpAlpha) << "\n";
    stream << "\t\t\tLogicOp " << toStr(rt.LogicOp) << "\n";
    stream << "\t\t\tRenderTargetWriteMask 0x" << std::hex
           << static_cast<unsigned>(rt.RenderTargetWriteMask) << std::dec << "\n";
  }

  stream << "\tSampleMask 0x" << std::hex << desc.SampleMask << std::dec << "\n";

  stream << "\tRasterizerState\n";
  stream << "\t\tFillMode " << toStr(desc.RasterizerState.FillMode) << "\n";
  stream << "\t\tCullMode " << toStr(desc.RasterizerState.CullMode) << "\n";
  stream << "\t\tFrontCounterClockwise "
         << (desc.RasterizerState.FrontCounterClockwise ? "TRUE" : "FALSE") << "\n";
  stream << "\t\tDepthBias " << desc.RasterizerState.DepthBias << "\n";
  stream << "\t\tDepthBiasClamp " << desc.RasterizerState.DepthBiasClamp << "\n";
  stream << "\t\tSlopeScaledDepthBias " << desc.RasterizerState.SlopeScaledDepthBias << "\n";
  stream << "\t\tDepthClipEnable " << (desc.RasterizerState.DepthClipEnable ? "TRUE" : "FALSE")
         << "\n";
  stream << "\t\tMultisampleEnable " << (desc.RasterizerState.MultisampleEnable ? "TRUE" : "FALSE")
         << "\n";
  stream << "\t\tAntialiasedLineEnable "
         << (desc.RasterizerState.AntialiasedLineEnable ? "TRUE" : "FALSE") << "\n";
  stream << "\t\tForcedSampleCount " << desc.RasterizerState.ForcedSampleCount << "\n";
  stream << "\t\tConservativeRaster " << toStr(desc.RasterizerState.ConservativeRaster) << "\n";

  stream << "\tDepthStencilState\n";
  stream << "\t\tDepthEnable " << (desc.DepthStencilState.DepthEnable ? "TRUE" : "FALSE") << "\n";
  stream << "\t\tDepthWriteMask " << toStr(desc.DepthStencilState.DepthWriteMask) << "\n";
  stream << "\t\tDepthFunc " << toStr(desc.DepthStencilState.DepthFunc) << "\n";
  stream << "\t\tStencilEnable " << (desc.DepthStencilState.StencilEnable ? "TRUE" : "FALSE")
         << "\n";
  stream << "\t\tStencilReadMask 0x" << std::hex
         << static_cast<unsigned>(desc.DepthStencilState.StencilReadMask) << std::dec << "\n";
  stream << "\t\tStencilWriteMask 0x" << std::hex
         << static_cast<unsigned>(desc.DepthStencilState.StencilWriteMask) << std::dec << "\n";
  stream << "\t\tFrontFace.StencilFailOp " << toStr(desc.DepthStencilState.FrontFace.StencilFailOp)
         << "\n";
  stream << "\t\tFrontFace.StencilDepthFailOp "
         << toStr(desc.DepthStencilState.FrontFace.StencilDepthFailOp) << "\n";
  stream << "\t\tFrontFace.StencilPassOp " << toStr(desc.DepthStencilState.FrontFace.StencilPassOp)
         << "\n";
  stream << "\t\tFrontFace.StencilFunc " << toStr(desc.DepthStencilState.FrontFace.StencilFunc)
         << "\n";
  stream << "\t\tBackFace.StencilFailOp " << toStr(desc.DepthStencilState.BackFace.StencilFailOp)
         << "\n";
  stream << "\t\tBackFace.StencilDepthFailOp "
         << toStr(desc.DepthStencilState.BackFace.StencilDepthFailOp) << "\n";
  stream << "\t\tBackFace.StencilPassOp " << toStr(desc.DepthStencilState.BackFace.StencilPassOp)
         << "\n";
  stream << "\t\tBackFace.StencilFunc " << toStr(desc.DepthStencilState.BackFace.StencilFunc)
         << "\n";

  stream << "\tInputLayout\n";
  stream << "\t\tNumElements " << desc.InputLayout.NumElements << "\n";
  for (unsigned i = 0; i < desc.InputLayout.NumElements; ++i) {
    const D3D12_INPUT_ELEMENT_DESC& el = desc.InputLayout.pInputElementDescs[i];
    stream << "\t\tElement[" << i << "]\n";
    stream << "\t\t\tSemanticName " << (el.SemanticName ? el.SemanticName : "") << "\n";
    stream << "\t\t\tSemanticIndex " << el.SemanticIndex << "\n";
    stream << "\t\t\tFormat " << toStr(el.Format) << "\n";
    stream << "\t\t\tInputSlot " << el.InputSlot << "\n";
    stream << "\t\t\tAlignedByteOffset " << el.AlignedByteOffset << "\n";
    stream << "\t\t\tInputSlotClass " << toStr(el.InputSlotClass) << "\n";
    stream << "\t\t\tInstanceDataStepRate " << el.InstanceDataStepRate << "\n";
  }

  stream << "\tIBStripCutValue " << toStr(desc.IBStripCutValue) << "\n";
  stream << "\tPrimitiveTopologyType " << toStr(desc.PrimitiveTopologyType) << "\n";

  stream << "\tNumRenderTargets " << desc.NumRenderTargets << "\n";
  for (unsigned i = 0; i < desc.NumRenderTargets; ++i) {
    stream << "\tRTVFormats[" << i << "] " << toStr(desc.RTVFormats[i]) << "\n";
  }
  stream << "\tDSVFormat " << toStr(desc.DSVFormat) << "\n";

  stream << "\tSampleDesc.Count " << desc.SampleDesc.Count << "\n";
  stream << "\tSampleDesc.Quality " << desc.SampleDesc.Quality << "\n";

  stream << "\tNodeMask 0x" << std::hex << desc.NodeMask << std::dec << "\n";
  stream << "\tCachedPSO.CachedBlobSizeInBytes " << desc.CachedPSO.CachedBlobSizeInBytes << "\n";

  stream << "\tFlags " << toStr(desc.Flags) << "\n";
}

void GraphicsPipelineState::DumpRenderTargetView(std::ofstream& stream,
                                                 const D3D12_RENDER_TARGET_VIEW_DESC& desc) {
  stream << toStr(desc.Format) << " " << toStr(desc.ViewDimension) << " {";
  switch (desc.ViewDimension) {
  case D3D12_RTV_DIMENSION_BUFFER:
    stream << desc.Buffer.FirstElement << ", " << desc.Buffer.NumElements;
    break;
  case D3D12_RTV_DIMENSION_TEXTURE1D:
    stream << desc.Texture1D.MipSlice;
    break;
  case D3D12_RTV_DIMENSION_TEXTURE1DARRAY:
    stream << desc.Texture1DArray.MipSlice << ", " << desc.Texture1DArray.FirstArraySlice << ", "
           << desc.Texture1DArray.ArraySize;
    break;
  case D3D12_RTV_DIMENSION_TEXTURE2D:
    stream << desc.Texture2D.MipSlice << ", " << desc.Texture2D.PlaneSlice;
    break;
  case D3D12_RTV_DIMENSION_TEXTURE2DARRAY:
    stream << desc.Texture2DArray.MipSlice << ", " << desc.Texture2DArray.FirstArraySlice << ", "
           << desc.Texture2DArray.ArraySize << ", " << desc.Texture2DArray.PlaneSlice;
    break;
  case D3D12_RTV_DIMENSION_TEXTURE2DMS:
    break;
  case D3D12_RTV_DIMENSION_TEXTURE2DMSARRAY:
    stream << desc.Texture2DMSArray.FirstArraySlice << ", " << desc.Texture2DMSArray.ArraySize;
    break;
  case D3D12_RTV_DIMENSION_TEXTURE3D:
    stream << desc.Texture3D.MipSlice << ", " << desc.Texture3D.FirstWSlice << ", "
           << desc.Texture3D.WSize;
    break;
  }
  stream << "}";
}

void GraphicsPipelineState::DumpDepthStencilView(std::ofstream& stream,
                                                 const D3D12_DEPTH_STENCIL_VIEW_DESC& desc) {
  stream << toStr(desc.Format) << " " << toStr(desc.ViewDimension) << " {";
  switch (desc.ViewDimension) {
  case D3D12_DSV_DIMENSION_TEXTURE1D:
    stream << desc.Texture1D.MipSlice;
    break;
  case D3D12_DSV_DIMENSION_TEXTURE1DARRAY:
    stream << desc.Texture1DArray.MipSlice << ", " << desc.Texture1DArray.FirstArraySlice << ", "
           << desc.Texture1DArray.ArraySize;
    break;
  case D3D12_DSV_DIMENSION_TEXTURE2D:
    stream << desc.Texture2D.MipSlice;
    break;
  case D3D12_DSV_DIMENSION_TEXTURE2DARRAY:
    stream << desc.Texture2DArray.MipSlice << ", " << desc.Texture2DArray.FirstArraySlice << ", "
           << desc.Texture2DArray.ArraySize;
    break;
  case D3D12_DSV_DIMENSION_TEXTURE2DMS:
    break;
  case D3D12_DSV_DIMENSION_TEXTURE2DMSARRAY:
    stream << desc.Texture2DMSArray.FirstArraySlice << ", " << desc.Texture2DMSArray.ArraySize;
    break;
  }
  stream << "} " << toStr(desc.Flags);
}

} // namespace DirectX
} // namespace gits
