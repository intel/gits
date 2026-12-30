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
  void SetStateDesc(const D3D12_GRAPHICS_PIPELINE_STATE_DESC_Argument* stateDesc) {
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

private:
  PipelineBindingState m_BindingState;
  PipelineShaderBindings m_ShaderBindings;
  bool m_DumpOnlyUsedBindings{};
  bool m_ShaderBindingsValid{};
  bool m_ShaderBindingsFailed{};
  DescriptorHeapTracker& m_DescriptorService;
  const D3D12_GRAPHICS_PIPELINE_STATE_DESC_Argument* m_StateDesc{};
  const D3D12_PIPELINE_STATE_STREAM_DESC_Argument* m_StateStreamDesc{};
  ObjectKey m_RootSignatureKey{};
  D3D12_ROOT_SIGNATURE_DESC2* m_RootSignatureDesc{};
  ObjectKey m_IndexBufferKey{};
  unsigned m_IndexBufferOffset{};
  unsigned m_IndexBufferSize{};

  struct VertexBuffer {
    ObjectKey Key{};
    unsigned Offset{};
    unsigned Size{};
    unsigned Stride{};
  };
  std::array<VertexBuffer, D3D12_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> m_VertexBuffers{};
  std::array<std::optional<DescriptorHeapTracker::Descriptor>, 8> m_RenderTargets{};
  std::optional<DescriptorHeapTracker::Descriptor> m_DepthStencil{};
  D3D12_PRIMITIVE_TOPOLOGY m_PrimitiveTopology{};
  std::optional<std::array<FLOAT, 4>> m_BlendFactor{};
  std::optional<UINT> m_StencilRef{};
  std::vector<D3D12_RECT> m_ScissorRects{};
  std::vector<D3D12_VIEWPORT> m_Viewports{};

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
