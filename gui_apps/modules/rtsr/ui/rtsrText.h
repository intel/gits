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
#include <ctime>
#include <optional>
#include <string>
#include <string_view>

// How the module spells wire values, on screen and in exported files, so the
// two can be compared, and how it reads them back from an exported file.

namespace gits::gui {

// Stage names are the Direct3D ones, for Vulkan sessions too. The wire enum
// aliases the Vulkan spellings onto the same values, so these cannot be listed
// as separate cases.
const char* StageText(rtsr::RTSR_SHADER_STAGE stage);

const char* PipelineTypeText(rtsr::RTSR_PIPELINE_TYPE type);
const char* BytecodeTypeText(rtsr::RTSR_BYTECODE_TYPE type);
const char* ApiText(rtsr::RTSR_API api);

// Uppercase, unpadded and without a prefix, which is how RTSREditor prints the
// same hashes. Keeping the two identical is what makes cross-checking a session
// against the old tool possible.
std::string HashText(rtsr::RTSR_HASH hash);

// The client sends the shader model as major * 10 + minor, or zero when it could
// not tell.
std::string ShaderModelText(size_t version);

// The values the functions above write as this text. Empty for a text that
// none of them writes. "Unknown" is the unknown value of each.
std::optional<rtsr::RTSR_SHADER_STAGE> StageFromText(std::string_view text);
std::optional<rtsr::RTSR_PIPELINE_TYPE> PipelineTypeFromText(std::string_view text);
std::optional<rtsr::RTSR_BYTECODE_TYPE> BytecodeTypeFromText(std::string_view text);
std::optional<rtsr::RTSR_API> ApiFromText(std::string_view text);

// One to sixteen hexadecimal digits, of either case.
std::optional<rtsr::RTSR_HASH> HashFromText(std::string_view text);

// Whether a text that filters pipelines can be the beginning of a hash as
// HashText writes it: eight to sixteen hexadecimal digits. A shorter text is
// left to names and ids, which it matches far more often than it is meant as
// a hash.
bool CanBeginHash(std::string_view text);
// Whether the hash, as HashText writes it, begins with the text, whatever the
// case of its letters.
bool HashBeginsWith(rtsr::RTSR_HASH hash, std::string_view text);

// A known shader model, exactly as ShaderModelText writes it.
std::optional<size_t> ShaderModelFromText(std::string_view text);

std::string ToLower(std::string text);

// A time by a strftime format, as local time or as UTC. The text has at most
// 31 characters.
std::string TimeText(std::time_t time, const char* format, bool utc);

} // namespace gits::gui
