// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "rtsr/ui/rtsrShaderFile.h"
#include "rtsr/toolchain/rtsrShaderToolchain.h"

#include <cstdint>
#include <fstream>
#include <string_view>
#include <system_error>
#include <utility>

namespace gits::gui {

namespace {

constexpr const char* FILE_EMPTY = "The file is empty.";

constexpr std::string_view UTF8_BYTE_ORDER_MARK = "\xEF\xBB\xBF";

// A DXBC container, which also wraps DXIL, or a SPIR-V module of either byte
// order.
bool IsShaderBytecode(std::string_view bytes) {
  return bytes.starts_with("DXBC") || bytes.starts_with("\x03\x02\x23\x07") ||
         bytes.starts_with("\x07\x23\x02\x03");
}

// Well-formed UTF-8 without NUL characters, which is what the editor shows and
// the compilers are given.
bool IsUtf8Text(std::string_view text) {
  const auto byte = [&text](size_t index) { return static_cast<unsigned char>(text[index]); };
  const auto inRange = [&](size_t index, unsigned char low, unsigned char high) {
    return index < text.size() && byte(index) >= low && byte(index) <= high;
  };

  for (size_t i = 0; i < text.size();) {
    const unsigned char lead = byte(i);
    if (lead == 0x00) {
      return false;
    }
    if (lead < 0x80) {
      ++i;
      continue;
    }

    // The range of the second byte is what rules out overlong forms,
    // surrogates and code points above U+10FFFF.
    size_t length{};
    unsigned char low = 0x80;
    unsigned char high = 0xBF;
    if (lead >= 0xC2 && lead <= 0xDF) {
      length = 2;
    } else if (lead >= 0xE0 && lead <= 0xEF) {
      length = 3;
      if (lead == 0xE0) {
        low = 0xA0;
      } else if (lead == 0xED) {
        high = 0x9F;
      }
    } else if (lead >= 0xF0 && lead <= 0xF4) {
      length = 4;
      if (lead == 0xF0) {
        low = 0x90;
      } else if (lead == 0xF4) {
        high = 0x8F;
      }
    } else {
      return false;
    }

    if (!inRange(i + 1, low, high)) {
      return false;
    }
    for (size_t trailing = 2; trailing < length; ++trailing) {
      if (!inRange(i + trailing, 0x80, 0xBF)) {
        return false;
      }
    }
    i += length;
  }
  return true;
}

} // namespace

std::string NormalizeShaderText(std::string text) {
  if (text.starts_with(UTF8_BYTE_ORDER_MARK)) {
    text.erase(0, UTF8_BYTE_ORDER_MARK.size());
  }
  std::erase(text, '\r');
  return text;
}

FileBytes ReadFileBytes(const std::filesystem::path& path, std::uintmax_t limit) {
  std::error_code error;
  const std::uintmax_t size = std::filesystem::file_size(path, error);
  if (error) {
    const bool missing = error == std::errc::no_such_file_or_directory;
    return {{}, missing ? "The file does not exist." : "The file could not be opened."};
  }
  if (size > limit) {
    return {{}, "The file is larger than " + std::to_string(limit / (1024u * 1024u)) + " MB."};
  }

  std::string bytes(static_cast<size_t>(size), '\0');
  std::ifstream file(path, std::ios::binary);
  if (!file.read(bytes.data(), static_cast<std::streamsize>(bytes.size()))) {
    return {{}, "The file could not be read."};
  }
  return {std::move(bytes), {}};
}

ShaderFileText CheckShaderText(std::string bytes) {
  if (bytes.empty()) {
    return {{}, FILE_EMPTY};
  }
  if (IsShaderBytecode(bytes)) {
    return {{}, "The file is shader bytecode, not source text."};
  }
  if (!IsUtf8Text(bytes)) {
    return {{}, "The file is not UTF-8 text."};
  }

  std::string text = NormalizeShaderText(std::move(bytes));
  if (text.empty()) {
    return {{}, FILE_EMPTY};
  }
  return {std::move(text), {}};
}

ShaderFileText ReadShaderText(const std::filesystem::path& path) {
  FileBytes file = ReadFileBytes(path, MAX_SHADER_TEXT_BYTES);
  if (!file.Error.empty()) {
    return {{}, std::move(file.Error)};
  }
  return CheckShaderText(std::move(file.Bytes));
}

bool WriteFile(const std::filesystem::path& path, const void* data, size_t size) {
  // Binary, so the bytes on disk are the bytes given, which are the ones a
  // content hash is computed from.
  std::ofstream file(path, std::ios::binary);
  file.write(static_cast<const char*>(data), static_cast<std::streamsize>(size));
  file.flush();
  return file.good();
}

bool WriteFile(const std::filesystem::path& path, const std::string& text) {
  return WriteFile(path, text.data(), text.size());
}

const char* SourceExtension(rtsr::SourceKind kind, rtsr::RTSR_BYTECODE_TYPE type) {
  switch (kind) {
  case rtsr::SourceKind::Hlsl:
    return ".hlsl";
  case rtsr::SourceKind::Glsl:
    return ".glsl";
  default:
    break;
  }
  switch (type) {
  case rtsr::RTSR_BYTECODE_TYPE_DXIL:
    return ".dxil.asm";
  case rtsr::RTSR_BYTECODE_TYPE_SPIRV:
    return ".spv.asm";
  default:
    return ".dxbc.asm";
  }
}

std::string PathText(const std::filesystem::path& path) {
  const std::u8string text = path.u8string();
  return {text.begin(), text.end()};
}

} // namespace gits::gui
