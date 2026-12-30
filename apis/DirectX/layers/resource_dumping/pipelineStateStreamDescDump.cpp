// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "pipelineStateStreamDescDump.h"
#include "shaderDump.h"
#include "to_string/toStr.h"
#include "to_string/enumToStrAuto.h"

#include <d3dx12/d3dx12_pipeline_state_stream.h>

#include <algorithm>

namespace gits {
namespace DirectX {

namespace {

// Returns 0 for a subobject type that is not supported
size_t GetSubobjectSize(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE subobjectType) {
  switch (subobjectType) {
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_ROOT_SIGNATURE);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_VS);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_PS);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_DS);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_HS);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_GS);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_CS);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_AS);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_MS);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_STREAM_OUTPUT);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_BLEND_DESC);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_SAMPLE_MASK);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_NODE_MASK);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_RASTERIZER);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER1:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_RASTERIZER1);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_RASTERIZER2);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL1);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL2);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_INPUT_LAYOUT);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_IB_STRIP_CUT_VALUE);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_PRIMITIVE_TOPOLOGY);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_RENDER_TARGET_FORMATS);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL_FORMAT);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_SAMPLE_DESC);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_CACHED_PSO);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_FLAGS);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_VIEW_INSTANCING);
  default:
    return 0;
  }
}

unsigned GetRenderTargetCount(const D3D12_RT_FORMAT_ARRAY& formats) {
  return std::min<unsigned>(formats.NumRenderTargets, D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT);
}

// The render target formats subobject can follow the blend one, which is dumped only for the
// render targets in use.
unsigned GetRenderTargetCount(const D3D12_PIPELINE_STATE_STREAM_DESC& desc) {
  size_t offset{};
  while (desc.SizeInBytes - offset >= sizeof(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE)) {
    void* data = static_cast<char*>(desc.pPipelineStateSubobjectStream) + offset;
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE subobjectType =
        *reinterpret_cast<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE*>(data);
    const size_t size = GetSubobjectSize(subobjectType);
    if (!size || size > desc.SizeInBytes - offset) {
      break;
    }
    if (subobjectType == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS) {
      D3D12_RT_FORMAT_ARRAY& formats =
          *static_cast<CD3DX12_PIPELINE_STATE_STREAM_RENDER_TARGET_FORMATS*>(data);
      return GetRenderTargetCount(formats);
    }
    offset += size;
  }
  return 0;
}

template <typename Desc>
void DumpRasterizer(std::ofstream& stream, const Desc& desc) {
  stream << "\t\tFillMode " << toStr(desc.FillMode) << "\n";
  stream << "\t\tCullMode " << toStr(desc.CullMode) << "\n";
  stream << "\t\tFrontCounterClockwise " << (desc.FrontCounterClockwise ? "TRUE" : "FALSE") << "\n";
  stream << "\t\tDepthBias " << desc.DepthBias << "\n";
  stream << "\t\tDepthBiasClamp " << desc.DepthBiasClamp << "\n";
  stream << "\t\tSlopeScaledDepthBias " << desc.SlopeScaledDepthBias << "\n";
  stream << "\t\tDepthClipEnable " << (desc.DepthClipEnable ? "TRUE" : "FALSE") << "\n";
  if constexpr (requires { desc.LineRasterizationMode; }) {
    stream << "\t\tLineRasterizationMode " << toStr(desc.LineRasterizationMode) << "\n";
  } else {
    stream << "\t\tMultisampleEnable " << (desc.MultisampleEnable ? "TRUE" : "FALSE") << "\n";
    stream << "\t\tAntialiasedLineEnable " << (desc.AntialiasedLineEnable ? "TRUE" : "FALSE")
           << "\n";
  }
  stream << "\t\tForcedSampleCount " << desc.ForcedSampleCount << "\n";
  stream << "\t\tConservativeRaster " << toStr(desc.ConservativeRaster) << "\n";
}

template <typename Desc>
void DumpStencilOp(std::ofstream& stream, const char* face, const Desc& desc) {
  stream << "\t\t" << face << ".StencilFailOp " << toStr(desc.StencilFailOp) << "\n";
  stream << "\t\t" << face << ".StencilDepthFailOp " << toStr(desc.StencilDepthFailOp) << "\n";
  stream << "\t\t" << face << ".StencilPassOp " << toStr(desc.StencilPassOp) << "\n";
  stream << "\t\t" << face << ".StencilFunc " << toStr(desc.StencilFunc) << "\n";
  if constexpr (requires { desc.StencilReadMask; }) {
    stream << "\t\t" << face << ".StencilReadMask 0x" << std::hex
           << static_cast<unsigned>(desc.StencilReadMask) << std::dec << "\n";
    stream << "\t\t" << face << ".StencilWriteMask 0x" << std::hex
           << static_cast<unsigned>(desc.StencilWriteMask) << std::dec << "\n";
  }
}

template <typename Desc>
void DumpDepthStencil(std::ofstream& stream, const Desc& desc) {
  stream << "\t\tDepthEnable " << (desc.DepthEnable ? "TRUE" : "FALSE") << "\n";
  stream << "\t\tDepthWriteMask " << toStr(desc.DepthWriteMask) << "\n";
  stream << "\t\tDepthFunc " << toStr(desc.DepthFunc) << "\n";
  stream << "\t\tStencilEnable " << (desc.StencilEnable ? "TRUE" : "FALSE") << "\n";
  if constexpr (requires { desc.StencilReadMask; }) {
    stream << "\t\tStencilReadMask 0x" << std::hex << static_cast<unsigned>(desc.StencilReadMask)
           << std::dec << "\n";
    stream << "\t\tStencilWriteMask 0x" << std::hex << static_cast<unsigned>(desc.StencilWriteMask)
           << std::dec << "\n";
  }
  DumpStencilOp(stream, "FrontFace", desc.FrontFace);
  DumpStencilOp(stream, "BackFace", desc.BackFace);
  if constexpr (requires { desc.DepthBoundsTestEnable; }) {
    stream << "\t\tDepthBoundsTestEnable " << (desc.DepthBoundsTestEnable ? "TRUE" : "FALSE")
           << "\n";
  }
}

} // namespace

void DumpPipelineStateStreamDesc(const D3D12_PIPELINE_STATE_STREAM_DESC_Argument& arg,
                                 std::ofstream& stream) {
  if (!arg.Value || !arg.Value->pPipelineStateSubobjectStream) {
    stream << "\tDescription not available\n";
    return;
  }
  const unsigned numRenderTargets = GetRenderTargetCount(*arg.Value);
  stream << "D3D12_PIPELINE_STATE_STREAM_DESC\n";
  size_t offset{};
  while (offset < arg.Value->SizeInBytes) {
    const size_t remaining = arg.Value->SizeInBytes - offset;
    if (remaining < sizeof(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE)) {
      stream << "\tTruncated subobject stream\n";
      return;
    }
    void* data = static_cast<char*>(arg.Value->pPipelineStateSubobjectStream) + offset;
    D3D12_PIPELINE_STATE_SUBOBJECT_TYPE subobjectType =
        *reinterpret_cast<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE*>(data);
    const size_t size = GetSubobjectSize(subobjectType);
    if (!size) {
      stream << "\tUnknown subobject type " << static_cast<unsigned>(subobjectType) << "\n";
      return;
    }
    if (size > remaining) {
      stream << "\tTruncated subobject " << toStr(subobjectType) << "\n";
      return;
    }
    switch (subobjectType) {
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE:
      stream << "\tRootSignature O" << arg.RootSignatureKey << "\n";
      break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS: {
      D3D12_SHADER_BYTECODE& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_VS*>(data);
      DumpShader(stream, "VS", desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS: {
      D3D12_SHADER_BYTECODE& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_PS*>(data);
      DumpShader(stream, "PS", desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS: {
      D3D12_SHADER_BYTECODE& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_DS*>(data);
      DumpShader(stream, "DS", desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS: {
      D3D12_SHADER_BYTECODE& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_HS*>(data);
      DumpShader(stream, "HS", desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS: {
      D3D12_SHADER_BYTECODE& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_GS*>(data);
      DumpShader(stream, "GS", desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS: {
      D3D12_SHADER_BYTECODE& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_CS*>(data);
      DumpShader(stream, "CS", desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS: {
      D3D12_SHADER_BYTECODE& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_AS*>(data);
      DumpShader(stream, "AS", desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS: {
      D3D12_SHADER_BYTECODE& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_MS*>(data);
      DumpShader(stream, "MS", desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT: {
      D3D12_STREAM_OUTPUT_DESC& desc =
          *static_cast<CD3DX12_PIPELINE_STATE_STREAM_STREAM_OUTPUT*>(data);
      stream << "\tStreamOutput\n";
      for (unsigned i = 0; desc.pSODeclaration && i < desc.NumEntries; ++i) {
        const D3D12_SO_DECLARATION_ENTRY& entry = desc.pSODeclaration[i];
        stream << "\t\tEntry[" << i << "]\n";
        stream << "\t\t\tStream " << entry.Stream << "\n";
        stream << "\t\t\tSemanticName " << (entry.SemanticName ? entry.SemanticName : "") << "\n";
        stream << "\t\t\tSemanticIndex " << entry.SemanticIndex << "\n";
        stream << "\t\t\tStartComponent " << static_cast<unsigned>(entry.StartComponent) << "\n";
        stream << "\t\t\tComponentCount " << static_cast<unsigned>(entry.ComponentCount) << "\n";
        stream << "\t\t\tOutputSlot " << static_cast<unsigned>(entry.OutputSlot) << "\n";
      }
      stream << "\t\tBufferStrides " << desc.NumStrides;
      for (unsigned i = 0; desc.pBufferStrides && i < desc.NumStrides; ++i) {
        stream << " " << desc.pBufferStrides[i];
      }
      stream << "\n";
      stream << "\t\tRasterizedStream " << desc.RasterizedStream << "\n";
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND: {
      D3D12_BLEND_DESC& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_BLEND_DESC*>(data);
      stream << "\tBlendState\n";
      stream << "\t\tAlphaToCoverageEnable " << (desc.AlphaToCoverageEnable ? "TRUE" : "FALSE")
             << "\n";
      stream << "\t\tIndependentBlendEnable " << (desc.IndependentBlendEnable ? "TRUE" : "FALSE")
             << "\n";
      for (unsigned i = 0; i < numRenderTargets; ++i) {
        const D3D12_RENDER_TARGET_BLEND_DESC& rt = desc.RenderTarget[i];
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
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK: {
      UINT& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_SAMPLE_MASK*>(data);
      stream << "\tSampleMask 0x" << std::hex << desc << std::dec << "\n";
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK: {
      UINT& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_NODE_MASK*>(data);
      stream << "\tNodeMask 0x" << std::hex << desc << std::dec << "\n";
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER: {
      D3D12_RASTERIZER_DESC& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_RASTERIZER*>(data);
      stream << "\tRasterizerState\n";
      DumpRasterizer(stream, desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER1: {
      D3D12_RASTERIZER_DESC1& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_RASTERIZER1*>(data);
      stream << "\tRasterizerState D3D12_RASTERIZER_DESC1\n";
      DumpRasterizer(stream, desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2: {
      D3D12_RASTERIZER_DESC2& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_RASTERIZER2*>(data);
      stream << "\tRasterizerState D3D12_RASTERIZER_DESC2\n";
      DumpRasterizer(stream, desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL: {
      D3D12_DEPTH_STENCIL_DESC& desc =
          *static_cast<CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL*>(data);
      stream << "\tDepthStencilState\n";
      DumpDepthStencil(stream, desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1: {
      D3D12_DEPTH_STENCIL_DESC1& desc =
          *static_cast<CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL1*>(data);
      stream << "\tDepthStencilState D3D12_DEPTH_STENCIL_DESC1\n";
      DumpDepthStencil(stream, desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2: {
      D3D12_DEPTH_STENCIL_DESC2& desc =
          *static_cast<CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL2*>(data);
      stream << "\tDepthStencilState D3D12_DEPTH_STENCIL_DESC2\n";
      DumpDepthStencil(stream, desc);
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT: {
      D3D12_INPUT_LAYOUT_DESC& desc =
          *static_cast<CD3DX12_PIPELINE_STATE_STREAM_INPUT_LAYOUT*>(data);
      stream << "\tInputLayout\n";
      stream << "\t\tNumElements " << desc.NumElements << "\n";
      for (unsigned i = 0; desc.pInputElementDescs && i < desc.NumElements; ++i) {
        const D3D12_INPUT_ELEMENT_DESC& element = desc.pInputElementDescs[i];
        stream << "\t\tElement[" << i << "]\n";
        stream << "\t\t\tSemanticName " << (element.SemanticName ? element.SemanticName : "")
               << "\n";
        stream << "\t\t\tSemanticIndex " << element.SemanticIndex << "\n";
        stream << "\t\t\tFormat " << toStr(element.Format) << "\n";
        stream << "\t\t\tInputSlot " << element.InputSlot << "\n";
        stream << "\t\t\tAlignedByteOffset " << element.AlignedByteOffset << "\n";
        stream << "\t\t\tInputSlotClass " << toStr(element.InputSlotClass) << "\n";
        stream << "\t\t\tInstanceDataStepRate " << element.InstanceDataStepRate << "\n";
      }
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE: {
      D3D12_INDEX_BUFFER_STRIP_CUT_VALUE& desc =
          *static_cast<CD3DX12_PIPELINE_STATE_STREAM_IB_STRIP_CUT_VALUE*>(data);
      stream << "\tIBStripCutValue " << toStr(desc) << "\n";
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY: {
      D3D12_PRIMITIVE_TOPOLOGY_TYPE& desc =
          *static_cast<CD3DX12_PIPELINE_STATE_STREAM_PRIMITIVE_TOPOLOGY*>(data);
      stream << "\tPrimitiveTopologyType " << toStr(desc) << "\n";
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS: {
      D3D12_RT_FORMAT_ARRAY& desc =
          *static_cast<CD3DX12_PIPELINE_STATE_STREAM_RENDER_TARGET_FORMATS*>(data);
      stream << "\tNumRenderTargets " << desc.NumRenderTargets << "\n";
      for (unsigned i = 0; i < GetRenderTargetCount(desc); ++i) {
        stream << "\tRTVFormats[" << i << "] " << toStr(desc.RTFormats[i]) << "\n";
      }
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT: {
      DXGI_FORMAT& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL_FORMAT*>(data);
      stream << "\tDSVFormat " << toStr(desc) << "\n";
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC: {
      DXGI_SAMPLE_DESC& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_SAMPLE_DESC*>(data);
      stream << "\tSampleDesc.Count " << desc.Count << "\n";
      stream << "\tSampleDesc.Quality " << desc.Quality << "\n";
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO: {
      D3D12_CACHED_PIPELINE_STATE& desc =
          *static_cast<CD3DX12_PIPELINE_STATE_STREAM_CACHED_PSO*>(data);
      stream << "\tCachedPSO.CachedBlobSizeInBytes " << desc.CachedBlobSizeInBytes << "\n";
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS: {
      D3D12_PIPELINE_STATE_FLAGS& desc = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_FLAGS*>(data);
      stream << "\tFlags " << toStr(desc) << "\n";
    } break;
    case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING: {
      D3D12_VIEW_INSTANCING_DESC& desc =
          *static_cast<CD3DX12_PIPELINE_STATE_STREAM_VIEW_INSTANCING*>(data);
      stream << "\tViewInstancing\n";
      stream << "\t\tViewInstanceCount " << desc.ViewInstanceCount << "\n";
      for (unsigned i = 0; desc.pViewInstanceLocations && i < desc.ViewInstanceCount; ++i) {
        const D3D12_VIEW_INSTANCE_LOCATION& location = desc.pViewInstanceLocations[i];
        stream << "\t\tViewInstanceLocation[" << i << "]\n";
        stream << "\t\t\tViewportArrayIndex " << location.ViewportArrayIndex << "\n";
        stream << "\t\t\tRenderTargetArrayIndex " << location.RenderTargetArrayIndex << "\n";
      }
      stream << "\t\tFlags " << toStr(desc.Flags) << "\n";
    } break;
    default:
      break;
    }
    offset += size;
  }
}

} // namespace DirectX
} // namespace gits
