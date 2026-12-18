// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"

#include <functional>

namespace gits {
namespace DirectX {

class PipelineStateInstrumentationService;

// Makes the DispatchRays and the ExecuteIndirect calls dumped by the pipeline state dump layer
// run with instrumented shaders. The pipeline state dump layer has to see the shader tables and
// the argument buffer of a command as they are in the stream, while the shader identifiers can be
// replaced only in the copies of the shader tables patched for the replay, and the layers that
// make the copies set their own pipeline to patch them. So this layer has to be handled after
// these layers.
class PipelineStateInstrumentationLayer : public Layer {
public:
  // Returns the DispatchRays arguments of an ExecuteIndirect call with the shader tables
  // replaced by the copies patched for the replay, null if there are none. The arguments are in
  // the argument buffer, so unlike the ones of DispatchRays they are not a part of the command.
  using ExecuteIndirectDispatchRaysGetter =
      std::function<const D3D12_DISPATCH_RAYS_DESC*(CommandKey callKey)>;

  explicit PipelineStateInstrumentationLayer(
      PipelineStateInstrumentationService& instrumentationService);

  void SetExecuteIndirectDispatchRaysGetter(ExecuteIndirectDispatchRaysGetter getter);

  void Pre(ID3D12GraphicsCommandList4DispatchRaysCommand& c) override;
  void Pre(ID3D12GraphicsCommandListExecuteIndirectCommand& c) override;

private:
  PipelineStateInstrumentationService& m_InstrumentationService;
  ExecuteIndirectDispatchRaysGetter m_ExecuteIndirectDispatchRaysGetter;
};

} // namespace DirectX
} // namespace gits
