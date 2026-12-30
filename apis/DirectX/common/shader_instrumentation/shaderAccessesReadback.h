// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "shaderAccessInstrumentation.h"
#include "resourceStateTracker.h"

#include <d3d12.h>
#include <wrl/client.h>
#include <memory>
#include <vector>

namespace gits {
namespace DirectX {

// Reads back the packed content of the buffer instrumented shaders record their accesses into.
// The readback is tied to the executions of the command lists, which are tracked outside of the
// instrumentation.
class ShaderAccessesReadback {
public:
  virtual ~ShaderAccessesReadback() = default;

  // Stages the copy of the packed accesses of a command, which are at the start of the buffer.
  // Once the copy is executed, its content has to be passed to ShaderAccesses::SetData. The
  // buffer and the objects the command uses have to be kept alive until then.
  virtual void StageShaderAccesses(ID3D12GraphicsCommandList* commandList,
                                   ID3D12Resource* buffer,
                                   BarrierState bufferState,
                                   std::shared_ptr<ShaderAccesses> accesses,
                                   std::vector<Microsoft::WRL::ComPtr<IUnknown>> keepAlive) = 0;

protected:
  ShaderAccessesReadback() = default;
  ShaderAccessesReadback(const ShaderAccessesReadback&) = default;
  ShaderAccessesReadback& operator=(const ShaderAccessesReadback&) = default;
};

} // namespace DirectX
} // namespace gits
