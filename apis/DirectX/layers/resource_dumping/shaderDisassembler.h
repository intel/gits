// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <d3d12.h>
#include <string>

namespace gits {
namespace DirectX {

std::string DisassembleShader(const D3D12_SHADER_BYTECODE& bytecode);

void ReleaseShaderDisassembler();

} // namespace DirectX
} // namespace gits
