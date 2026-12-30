// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <d3d12.h>
#include <wrl/client.h>
#include <dxcapi.h>
#include <string>

namespace gits {
namespace DirectX {

// DXC instances the conversion works with
struct DxbcShaderConversionTools {
  IDxcUtils* Utils{};
  IDxcCompiler3* Compiler{};
  IDxcAssembler* Assembler{};
  IDxcValidator* Validator{};
};

// Converts a DXBC shader to a DXIL container with the converter of Windows (dxilconv.dll).
// D3D12 takes only DXIL shaders signed by the DXIL validator, which the output of the converter
// is not meant for, so the module is changed to what the validator accepts. The container is not
// signed.
// Returns false with the error set if the shader can't be converted.
bool ConvertDxbcShaderToDxil(const DxbcShaderConversionTools& tools,
                             const D3D12_SHADER_BYTECODE& bytecode,
                             Microsoft::WRL::ComPtr<IDxcBlob>& container,
                             std::string& error);

void ReleaseDxbcShaderConverter();

} // namespace DirectX
} // namespace gits
