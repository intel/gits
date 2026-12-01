// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "shaderDisassembler.h"
#include "log.h"

#include <wrl/client.h>
#include <dxcapi.h>
#include <d3dcompiler.h>

namespace gits {
namespace DirectX {

namespace {

HRESULT CreateDxcCompiler(IDxcCompiler3** compiler) {
  // dxcompiler.dll is delay loaded, guard against missing dll
  __try {
    return DxcCreateInstance(CLSID_DxcCompiler, __uuidof(IDxcCompiler3),
                             reinterpret_cast<void**>(compiler));
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return E_FAIL;
  }
}

IDxcCompiler3* GetDxcCompiler() {
  static Microsoft::WRL::ComPtr<IDxcCompiler3> compiler;
  static bool initialized = false;
  if (!initialized) {
    initialized = true;
    HRESULT hr = CreateDxcCompiler(compiler.ReleaseAndGetAddressOf());
    if (FAILED(hr)) {
      LOG_ERROR << "PipelineStateDump: Failed to create DXC compiler instance";
      compiler.Reset();
    }
  }
  return compiler.Get();
}

bool DisassembleDxc(const D3D12_SHADER_BYTECODE& bytecode, std::string& out) {
  IDxcCompiler3* compiler = GetDxcCompiler();
  if (!compiler) {
    return false;
  }
  DxcBuffer buffer{};
  buffer.Ptr = bytecode.pShaderBytecode;
  buffer.Size = bytecode.BytecodeLength;
  buffer.Encoding = 0;

  Microsoft::WRL::ComPtr<IDxcResult> result;
  HRESULT hr = compiler->Disassemble(&buffer, IID_PPV_ARGS(&result));
  if (FAILED(hr) || !result) {
    return false;
  }
  HRESULT status = S_OK;
  if (FAILED(result->GetStatus(&status)) || FAILED(status)) {
    return false;
  }
  Microsoft::WRL::ComPtr<IDxcBlobUtf8> disassembly;
  hr = result->GetOutput(DXC_OUT_DISASSEMBLY, IID_PPV_ARGS(&disassembly), nullptr);
  if (FAILED(hr) || !disassembly || disassembly->GetStringLength() == 0) {
    return false;
  }
  out.assign(disassembly->GetStringPointer(), disassembly->GetStringLength());
  return true;
}

bool DisassembleFxc(const D3D12_SHADER_BYTECODE& bytecode, std::string& out) {
  Microsoft::WRL::ComPtr<ID3DBlob> disassembly;
  HRESULT hr =
      D3DDisassemble(bytecode.pShaderBytecode, bytecode.BytecodeLength, 0, nullptr, &disassembly);
  if (FAILED(hr) || !disassembly) {
    return false;
  }
  out.assign(static_cast<const char*>(disassembly->GetBufferPointer()),
             disassembly->GetBufferSize());
  while (!out.empty() && out.back() == '\0') {
    out.pop_back();
  }
  return true;
}

} // namespace

std::string DisassembleShader(const D3D12_SHADER_BYTECODE& bytecode) {
  if (!bytecode.pShaderBytecode || !bytecode.BytecodeLength) {
    return {};
  }
  std::string out;
  if (DisassembleDxc(bytecode, out)) {
    return out;
  }
  if (DisassembleFxc(bytecode, out)) {
    return out;
  }
  return "<disassembly failed>";
}

} // namespace DirectX
} // namespace gits
