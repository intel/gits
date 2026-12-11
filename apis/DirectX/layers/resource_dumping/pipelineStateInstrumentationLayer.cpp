// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "pipelineStateInstrumentationLayer.h"
#include "pipelineStateDumpLayer.h"

namespace gits {
namespace DirectX {

PipelineStateInstrumentationLayer::PipelineStateInstrumentationLayer(
    PipelineStateDumpLayer& pipelineStateDumpLayer)
    : Layer("PipelineStateInstrumentation"), m_PipelineStateDumpLayer(pipelineStateDumpLayer) {}

void PipelineStateInstrumentationLayer::Pre(ID3D12GraphicsCommandList4DispatchRaysCommand& c) {
  m_PipelineStateDumpLayer.BeginDispatchRaysInstrumentation(c);
}

} // namespace DirectX
} // namespace gits
