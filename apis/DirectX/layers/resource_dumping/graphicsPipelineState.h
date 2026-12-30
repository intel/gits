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
#include "commandsCustom.h"
#include "pipelineBindingState.h"
#include "pipelineStateExecuteIndirectDump.h"
#include "descriptorHeapTracker.h"
#include "descriptorRootSignatureService.h"
#include "shaderReflection.h"

#include <filesystem>
#include <fstream>
#include <array>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace gits {
namespace DirectX {

class GraphicsPipelineState {
public:
  GraphicsPipelineState(DescriptorHeapTracker& descriptorService, bool dumpOnlyUsedBindings);
  void Reset();
  void SetStateDesc(ObjectKey pipelineStateKey,
                    const D3D12_GRAPHICS_PIPELINE_STATE_DESC_Argument* stateDesc) {
    m_PipelineStateKey = pipelineStateKey;
    m_StateDesc = stateDesc;
    m_StateStreamDesc = nullptr;
    m_ShaderBindingsValid = false;
    ResetPipelineDynamicState();
  }
  void SetStateDesc(ObjectKey pipelineStateKey,
                    const D3D12_PIPELINE_STATE_STREAM_DESC_Argument* stateDesc) {
    m_PipelineStateKey = pipelineStateKey;
    m_StateStreamDesc = stateDesc;
    m_StateDesc = nullptr;
    m_ShaderBindingsValid = false;
    ResetPipelineDynamicState();
  }
  // Sets a pipeline state whose description is not known
  void ClearStateDesc(ObjectKey pipelineStateKey) {
    m_PipelineStateKey = pipelineStateKey;
    m_StateDesc = nullptr;
    m_StateStreamDesc = nullptr;
    m_ShaderBindings.Reset();
    m_ShaderBindingsValid = false;
    m_ShaderBindingsFailed = false;
    ResetPipelineDynamicState();
  }
  void DrawInstanced(ID3D12GraphicsCommandListDrawInstancedCommand& c);
  void DrawIndexedInstanced(ID3D12GraphicsCommandListDrawIndexedInstancedCommand& c);
  void ExecuteIndirect(const ExecuteIndirectState& executeIndirect) {
    m_ExecuteIndirect = executeIndirect;
  }
  // Resets what the arguments of ExecuteIndirect set, as the command does once it is done
  void ResetIndirectArguments(const D3D12_COMMAND_SIGNATURE_DESC& commandSignature);
  // Descriptors accessed by the shaders of the command the state is dumped for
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
  void DumpState(const std::wstring& dumpDir);
  void SetRootSignature(ObjectKey rootSignatureKey, D3D12_ROOT_SIGNATURE_DESC2* desc);
  void IASetIndexBuffer(ID3D12GraphicsCommandListIASetIndexBufferCommand& c);
  void IASetVertexBuffers(ID3D12GraphicsCommandListIASetVertexBuffersCommand& c);
  void IASetPrimitiveTopology(ID3D12GraphicsCommandListIASetPrimitiveTopologyCommand& c);
  void OMSetBlendFactor(ID3D12GraphicsCommandListOMSetBlendFactorCommand& c);
  void OMSetRenderTargets(ID3D12GraphicsCommandListOMSetRenderTargetsCommand& c);
  void OMSetStencilRef(ID3D12GraphicsCommandListOMSetStencilRefCommand& c);
  void RSSetScissorRects(ID3D12GraphicsCommandListRSSetScissorRectsCommand& c);
  void RSSetViewports(ID3D12GraphicsCommandListRSSetViewportsCommand& c);
  void SOSetTargets(ID3D12GraphicsCommandListSOSetTargetsCommand& c);
  // Binds the render targets and the depth stencil, which are unbound once the render pass ends
  void BeginRenderPass(ID3D12GraphicsCommandList4BeginRenderPassCommand& c);
  void EndRenderPass();
  void OMSetDepthBounds(ID3D12GraphicsCommandList1OMSetDepthBoundsCommand& c);
  void OMSetFrontAndBackStencilRef(ID3D12GraphicsCommandList8OMSetFrontAndBackStencilRefCommand& c);
  void RSSetDepthBias(ID3D12GraphicsCommandList9RSSetDepthBiasCommand& c);
  void IASetIndexBufferStripCutValue(
      ID3D12GraphicsCommandList9IASetIndexBufferStripCutValueCommand& c);
  void RSSetShadingRate(ID3D12GraphicsCommandList5RSSetShadingRateCommand& c);
  void RSSetShadingRateImage(ID3D12GraphicsCommandList5RSSetShadingRateImageCommand& c);
  void SetSamplePositions(ID3D12GraphicsCommandList1SetSamplePositionsCommand& c);
  void SetViewInstanceMask(ID3D12GraphicsCommandList1SetViewInstanceMaskCommand& c);
  void SetGraphicsRoot32BitConstant(
      ID3D12GraphicsCommandListSetGraphicsRoot32BitConstantCommand& c);
  void SetGraphicsRoot32BitConstants(
      ID3D12GraphicsCommandListSetGraphicsRoot32BitConstantsCommand& c);
  void SetGraphicsRootConstantBufferView(
      ID3D12GraphicsCommandListSetGraphicsRootConstantBufferViewCommand& c);
  void SetGraphicsRootUnorderedAccessView(
      ID3D12GraphicsCommandListSetGraphicsRootUnorderedAccessViewCommand& c);
  void SetGraphicsRootShaderResourceView(
      ID3D12GraphicsCommandListSetGraphicsRootShaderResourceViewCommand& c);
  void SetGraphicsRootDescriptorTable(
      ID3D12GraphicsCommandListSetGraphicsRootDescriptorTableCommand& c);

private:
  void DumpState(std::ofstream& stream);
  void DumpStateDesc(std::ofstream& stream);
  void DumpRenderTargetView(std::ofstream& stream, const D3D12_RENDER_TARGET_VIEW_DESC& desc);
  void DumpDepthStencilView(std::ofstream& stream, const D3D12_DEPTH_STENCIL_VIEW_DESC& desc);
  const PipelineShaderBindings* GetShaderBindings();
  // Setting a pipeline state sets the depth bias and the index buffer strip cut value back to
  // the ones of the pipeline state
  void ResetPipelineDynamicState() {
    m_DepthBias.reset();
    m_IndexBufferStripCutValue.reset();
  }

private:
  PipelineBindingState m_BindingState;
  PipelineShaderBindings m_ShaderBindings;
  bool m_DumpOnlyUsedBindings{};
  bool m_ShaderBindingsValid{};
  bool m_ShaderBindingsFailed{};
  DescriptorHeapTracker& m_DescriptorService;
  ObjectKey m_PipelineStateKey{};
  const D3D12_GRAPHICS_PIPELINE_STATE_DESC_Argument* m_StateDesc{};
  const D3D12_PIPELINE_STATE_STREAM_DESC_Argument* m_StateStreamDesc{};
  ObjectKey m_RootSignatureKey{};
  D3D12_ROOT_SIGNATURE_DESC2* m_RootSignatureDesc{};
  ObjectKey m_IndexBufferKey{};
  unsigned m_IndexBufferOffset{};
  unsigned m_IndexBufferSize{};
  DXGI_FORMAT m_IndexBufferFormat{};
  // Set if the index buffer strip cut value of the pipeline state is overridden
  std::optional<D3D12_INDEX_BUFFER_STRIP_CUT_VALUE> m_IndexBufferStripCutValue{};

  struct VertexBuffer {
    ObjectKey Key{};
    unsigned Offset{};
    unsigned Size{};
    unsigned Stride{};
  };
  std::array<VertexBuffer, D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> m_VertexBuffers{};

  struct StreamOutputBuffer {
    ObjectKey Key{};
    unsigned Offset{};
    UINT64 Size{};
    ObjectKey FilledSizeKey{};
    unsigned FilledSizeOffset{};
  };
  std::array<StreamOutputBuffer, D3D12_SO_BUFFER_SLOT_COUNT> m_StreamOutputBuffers{};

  std::array<std::optional<DescriptorHeapTracker::Descriptor>, 8> m_RenderTargets{};
  std::optional<DescriptorHeapTracker::Descriptor> m_DepthStencil{};

  struct RenderPassAccess {
    D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE Beginning{};
    D3D12_RENDER_PASS_ENDING_ACCESS_TYPE Ending{};
  };
  struct RenderPass {
    D3D12_RENDER_PASS_FLAGS Flags{};
    std::array<RenderPassAccess, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT> RenderTargets{};
    RenderPassAccess Depth{};
    RenderPassAccess Stencil{};
  };
  // Set while in a render pass
  std::optional<RenderPass> m_RenderPass{};

  D3D12_PRIMITIVE_TOPOLOGY m_PrimitiveTopology{};
  std::optional<std::array<FLOAT, 4>> m_BlendFactor{};
  std::optional<UINT> m_StencilRef{};
  // Set if the back stencil reference value is set apart from the front one
  std::optional<UINT> m_BackStencilRef{};
  std::vector<D3D12_RECT> m_ScissorRects{};
  std::vector<D3D12_VIEWPORT> m_Viewports{};

  struct DepthBounds {
    FLOAT Min{};
    FLOAT Max{};
  };
  std::optional<DepthBounds> m_DepthBounds{};
  struct DepthBiasState {
    FLOAT Bias{};
    FLOAT Clamp{};
    FLOAT SlopeScaled{};
  };
  // Set if the depth bias of the pipeline state is overridden
  std::optional<DepthBiasState> m_DepthBias{};
  struct ShadingRate {
    D3D12_SHADING_RATE Base{};
    std::array<D3D12_SHADING_RATE_COMBINER, D3D12_RS_SET_SHADING_RATE_COMBINER_COUNT> Combiners{};
  };
  std::optional<ShadingRate> m_ShadingRate{};
  ObjectKey m_ShadingRateImageKey{};
  struct SamplePositions {
    UINT NumSamplesPerPixel{};
    UINT NumPixels{};
    std::vector<D3D12_SAMPLE_POSITION> Positions;
  };
  std::optional<SamplePositions> m_SamplePositions{};
  std::optional<UINT> m_ViewInstanceMask{};

  struct DrawInstancedCommand {
    CommandKey Key{};
    UINT VertexCountPerInstance{};
    UINT InstanceCount{};
    UINT StartVertexLocation{};
    UINT StartInstanceLocation{};
  };
  std::optional<DrawInstancedCommand> m_DrawInstanced;
  struct DrawIndexedInstancedCommand {
    CommandKey Key{};
    UINT IndexCountPerInstance{};
    UINT InstanceCount{};
    UINT StartIndexLocation{};
    INT BaseVertexLocation{};
    UINT StartInstanceLocation{};
  };
  std::optional<DrawIndexedInstancedCommand> m_DrawIndexedInstanced;
  std::optional<ExecuteIndirectState> m_ExecuteIndirect;
  std::shared_ptr<ShaderAccesses> m_ShaderAccesses;
};

} // namespace DirectX
} // namespace gits
