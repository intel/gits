// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "rtsr/shared/server/rtsrSessionStore.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace gits::rtsr {

enum class SourceKind {
  Hlsl,
  Glsl,
  Disassembly
};

struct ShaderSource {
  SourceKind Kind{SourceKind::Disassembly};
  std::string Text;
  std::string Diagnostic;
  // The entrypoint emitted into Text. It comes from the intermediate SPIR-V,
  // not from the placeholder name attached during pipeline harvesting.
  std::string EntrypointName;
};

struct ShaderCompileInput {
  RTSR_SHADER_STAGE Stage{RTSR_SHADER_STAGE_UNKNOWN};
  size_t D3DShaderVersion{};
  std::string EntrypointName;
  std::string OriginalEntrypointName;
  // Source to compile, or disassembly to assemble.
  std::string Source;
  RTSR_API TargetApi{RTSR_API_UNKNOWN};
};

struct ShaderCompileResult {
  std::vector<uint8_t> Bytecode;
  std::string EntrypointName;
  // Contains warnings on success and the reason on failure.
  std::string Diagnostic;

  explicit operator bool() const {
    return !Bytecode.empty();
  }
};

// CPU-only conversion. Call off the UI thread with an owned snapshot of the blob.
ShaderSource Decompile(const SessionStore::ShaderBlob& blob,
                       const std::filesystem::path& playerPath);

// The bytecode as text: DXC's disassembly for DXIL and DXBC, SPIRV-Tools' for
// SPIR-V. CPU-only; call it off the UI thread with an owned copy of the blob.
ShaderSource Disassemble(const SessionStore::ShaderBlob& blob,
                         const std::filesystem::path& playerPath);

// Compiles reconstructed HLSL into a validated DXIL container. CPU-only and
// potentially slow: call it off the UI thread.
ShaderCompileResult CompileHlslToDxil(const ShaderCompileInput& input,
                                      const std::vector<uint8_t>& originalBytecode,
                                      const std::filesystem::path& playerPath);
// The module it returns has the SPIR-V version of originalBytecode. A module
// that declares a capability or an extension which originalBytecode does not
// is refused: only what the original declares is known to be enabled on the
// device. The capabilities every Vulkan device has are exempt. The source
// reconstructed from some shaders is refused as it is, for this reason or
// another; when the source fails, the diagnostic also says if the unedited one
// fails too.
ShaderCompileResult CompileGlslToSpirv(const ShaderCompileInput& input,
                                       const std::vector<uint8_t>& originalBytecode);

// Assemble input.Source, the text Disassemble returns with its edits, into
// bytecode that can replace originalBytecode: a DXIL container that DXC has
// validated and signed, or a validated SPIR-V module of the original's SPIR-V
// version. As for compiled source, a result whose interface differs from the
// original's is refused, and so is a SPIR-V module that declares more than the
// original, as CompileGlslToSpirv describes. When DXIL fails, the diagnostic
// also says if the shader's unedited disassembly fails too, in which case no
// edit can succeed. CPU-only: call them off the UI thread.
ShaderCompileResult AssembleDxil(const ShaderCompileInput& input,
                                 const std::vector<uint8_t>& originalBytecode,
                                 const std::filesystem::path& playerPath);
ShaderCompileResult AssembleSpirv(const ShaderCompileInput& input,
                                  const std::vector<uint8_t>& originalBytecode);

// Builds input.Source, the edited text of a shader, into bytecode that can
// replace the original, with the one of the four functions above that fits:
// disassembly is assembled and reconstructed source is compiled, for DXIL in a
// DirectX 12 run and for SPIR-V in a Vulkan run. Any other pair of API and
// bytecode type has no toolchain and is refused, and so is a DXIL shader whose
// shader model is not input.D3DShaderVersion. CPU-only and potentially slow:
// call it off the UI thread.
ShaderCompileResult BuildReplacement(const ShaderCompileInput& input,
                                     bool assembly,
                                     const SessionStore::ShaderBlob& original,
                                     const std::filesystem::path& playerPath);

} // namespace gits::rtsr
