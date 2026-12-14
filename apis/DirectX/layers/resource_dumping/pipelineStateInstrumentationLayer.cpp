// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "pipelineStateInstrumentationLayer.h"
#include "pipelineStateDumpLayer.h"

#include <utility>

namespace gits {
namespace DirectX {

PipelineStateInstrumentationLayer::PipelineStateInstrumentationLayer(
    PipelineStateDumpLayer& pipelineStateDumpLayer)
    : Layer("PipelineStateInstrumentation"), m_PipelineStateDumpLayer(pipelineStateDumpLayer) {}

void PipelineStateInstrumentationLayer::SetExecuteIndirectDispatchRaysGetter(
    ExecuteIndirectDispatchRaysGetter getter) {
  m_ExecuteIndirectDispatchRaysGetter = std::move(getter);
}

void PipelineStateInstrumentationLayer::Pre(ID3D12GraphicsCommandList4DispatchRaysCommand& c) {
  m_PipelineStateDumpLayer.BeginDispatchRaysInstrumentation(c);
}

void PipelineStateInstrumentationLayer::Pre(ID3D12GraphicsCommandListExecuteIndirectCommand& c) {
  const D3D12_DISPATCH_RAYS_DESC* desc =
      m_ExecuteIndirectDispatchRaysGetter ? m_ExecuteIndirectDispatchRaysGetter(c.Key) : nullptr;
  m_PipelineStateDumpLayer.BeginExecuteIndirectInstrumentation(c, desc);
}

} // namespace DirectX
} // namespace gits
