// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <d3d12.h>
#include <fstream>
#include <string>

namespace gits {
namespace DirectX {

void DumpShader(std::ofstream& stream,
                const char* name,
                const D3D12_SHADER_BYTECODE& bytecode,
                const std::string& indent = "\t");

} // namespace DirectX
} // namespace gits
