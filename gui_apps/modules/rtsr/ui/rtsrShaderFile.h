// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "rtsr/shared/protocol/rtsrWireTypes.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>

namespace gits::rtsr {
enum class SourceKind;
}

// Shader files as the module writes and reads them, for the export, the import
// and the editor's Load and Save.

namespace gits::gui {

// The file that describes an export, which an import reads first, and what it
// says of its own format.
constexpr const char* SHADER_MANIFEST_FILE = "manifest.json";
constexpr const char* SHADER_MANIFEST_FORMAT = "gits-rtsr-shader-export";
constexpr int SHADER_MANIFEST_VERSION = 1;

// The largest text taken from a file. Far more than a shader source needs. The
// editor lays out all of its text on the UI thread, so a large file picked by
// mistake would stall it.
constexpr std::uintmax_t MAX_SHADER_TEXT_BYTES = 16u * 1024u * 1024u;

// The form the export writes and every reader compares with: no byte order
// mark, LF line endings.
std::string NormalizeShaderText(std::string text);

struct FileBytes {
  std::string Bytes;
  // Why the file was not read. Empty when Bytes holds it.
  std::string Error;
};

// Reads a whole file as it is. One above the limit is refused unread.
FileBytes ReadFileBytes(const std::filesystem::path& path, std::uintmax_t limit);

struct ShaderFileText {
  std::string Text;
  // Why the file was refused. Empty when Text holds the file.
  std::string Error;
};

// Normalizes the bytes of a file into text for the editor and the toolchain.
// Refuses what they cannot take as text: nothing at all, shader bytecode, and
// anything that is not UTF-8.
ShaderFileText CheckShaderText(std::string bytes);

// Reads a source file for the editor: ReadFileBytes up to the text limit, then
// CheckShaderText.
ShaderFileText ReadShaderText(const std::filesystem::path& path);

bool WriteFile(const std::filesystem::path& path, const void* data, size_t size);
bool WriteFile(const std::filesystem::path& path, const std::string& text);

// The extension, with its dot, of a file holding this kind of text: source by
// its language, disassembly by the type of bytecode it was disassembled from.
const char* SourceExtension(rtsr::SourceKind kind, rtsr::RTSR_BYTECODE_TYPE type);

// The extension, with its dot, of the file that holds the source a shader was
// compiled from, by the kind of that source. It tells the file from the source
// reconstructed from the same shader.
const char* OriginalSourceExtension(rtsr::SourceKind kind);

// UTF-8, which is what JSON and Markdown are written in and what ImGui shows.
std::string PathText(const std::filesystem::path& path);

} // namespace gits::gui
