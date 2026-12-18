// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "pipelineStateInstrumentationLayer.h"
#include "pipelineStateInstrumentationService.h"

#include <utility>

namespace gits {
namespace DirectX {

PipelineStateInstrumentationLayer::PipelineStateInstrumentationLayer(
    PipelineStateInstrumentationService& instrumentationService)
    : Layer("PipelineStateInstrumentation"), m_InstrumentationService(instrumentationService) {}

void PipelineStateInstrumentationLayer::SetExecuteIndirectDispatchRaysGetter(
    ExecuteIndirectDispatchRaysGetter getter) {
  m_ExecuteIndirectDispatchRaysGetter = std::move(getter);
}

void PipelineStateInstrumentationLayer::Pre(ID3D12GraphicsCommandList4DispatchRaysCommand& c) {
  m_InstrumentationService.BeginDispatchRays(c);
}

void PipelineStateInstrumentationLayer::Pre(ID3D12GraphicsCommandListExecuteIndirectCommand& c) {
  const D3D12_DISPATCH_RAYS_DESC* desc =
      m_ExecuteIndirectDispatchRaysGetter ? m_ExecuteIndirectDispatchRaysGetter(c.Key) : nullptr;
  m_InstrumentationService.BeginExecuteIndirect(c, desc);
}

} // namespace DirectX
} // namespace gits
