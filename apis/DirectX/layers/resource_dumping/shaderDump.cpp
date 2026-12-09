// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "shaderDump.h"
#include "shaderDisassembler.h"
#include "configurationLib.h"

#include <sstream>
#include <string>

namespace gits {
namespace DirectX {

void DumpShader(std::ofstream& stream,
                const char* name,
                const D3D12_SHADER_BYTECODE& bytecode,
                const std::string& indent) {
  stream << indent << name << " BytecodeLength " << bytecode.BytecodeLength << "\n";
  if (!Configurator::Get().directx.features.pipelineStateDump.disassembleShaders ||
      !bytecode.pShaderBytecode || !bytecode.BytecodeLength) {
    return;
  }
  std::string disassembly = DisassembleShader(bytecode);
  stream << indent << "\t--- " << name << " disassembly begin ---\n";
  std::istringstream lines(disassembly);
  std::string line;
  while (std::getline(lines, line)) {
    if (!line.empty() && line.back() == '\r') {
      line.pop_back();
    }
    stream << indent << "\t" << line << "\n";
  }
  stream << indent << "\t--- " << name << " disassembly end ---\n";
}

} // namespace DirectX
} // namespace gits
