// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"

namespace gits {
namespace DirectX {

class PipelineStateDumpLayer;

// Makes the DispatchRays calls dumped by the pipeline state dump layer run with instrumented
// shaders. The pipeline state dump layer has to see the shader tables of a command as they are
// in the stream, while the shader identifiers in them can be replaced only in the copies
// patched for the replay. So this layer has to be handled after the layers that make the
// copies.
class PipelineStateInstrumentationLayer : public Layer {
public:
  explicit PipelineStateInstrumentationLayer(PipelineStateDumpLayer& pipelineStateDumpLayer);

  void Pre(ID3D12GraphicsCommandList4DispatchRaysCommand& c) override;

private:
  PipelineStateDumpLayer& m_PipelineStateDumpLayer;
};

} // namespace DirectX
} // namespace gits
