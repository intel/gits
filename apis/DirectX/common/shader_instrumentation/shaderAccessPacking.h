// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "shaderAccessInstrumentation.h"

#include <d3d12.h>
#include <wrl/client.h>
#include <string>

namespace gits {
namespace DirectX {

// Packs the buffer instrumented shaders record into, with a compute shader run in the command
// list of the instrumented command. The packed content is what ShaderAccesses takes.
class ShaderAccessPacking {
public:
  // Returns false with the error set if the shader can't be run
  bool Initialize(ID3D12Device* device, std::string& error);
  // Packs what a command recorded at the start of the buffer to the start of the packed buffer.
  // Both buffers have to be in the unordered access state. The compute root signature with its
  // root arguments and the pipeline state of the command list are replaced.
  void Pack(ID3D12GraphicsCommandList* commandList,
            ID3D12Resource* buffer,
            ID3D12Resource* packedBuffer,
            const ShaderAccesses& accesses) const;

private:
  Microsoft::WRL::ComPtr<ID3D12RootSignature> m_RootSignature;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> m_PipelineState;
  bool m_Initialized{};
  std::string m_Error;
};

} // namespace DirectX
} // namespace gits
