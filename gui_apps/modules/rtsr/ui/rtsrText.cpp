// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "rtsr/ui/rtsrText.h"
#include "rtsr/ui/rtsrLabels.h"

#include <algorithm>
#include <cctype>
#include <charconv>
#include <cstdint>
#include <ctime>
#include <sstream>
#include <system_error>

namespace gits::gui {

namespace {

using LB = RtsrLabels;

// The value from first to last that write spells as text. The names are looked
// up in the function that writes them, so reading cannot drift from writing.
template <typename Value>
std::optional<Value> FromText(std::string_view text,
                              Value first,
                              Value last,
                              const char* (*write)(Value)) {
  for (auto value = static_cast<int32_t>(first); value <= static_cast<int32_t>(last); ++value) {
    if (text == write(static_cast<Value>(value))) {
      return static_cast<Value>(value);
    }
  }
  return std::nullopt;
}

// A number written with digits only, in full.
template <typename Number>
std::optional<Number> NumberFromText(std::string_view text, int base) {
  Number number{};
  const char* end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, number, base);
  if (text.empty() || parsed.ec != std::errc() || parsed.ptr != end) {
    return std::nullopt;
  }
  return number;
}

} // namespace

const char* StageText(rtsr::RTSR_SHADER_STAGE stage) {
  switch (stage) {
  case rtsr::RTSR_SHADER_STAGE_VERTEX:
    return "Vertex";
  case rtsr::RTSR_SHADER_STAGE_TESSELLATION_CONTROL:
    return "Hull";
  case rtsr::RTSR_SHADER_STAGE_TESSELLATION_EVALUATION:
    return "Domain";
  case rtsr::RTSR_SHADER_STAGE_GEOMETRY:
    return "Geometry";
  case rtsr::RTSR_SHADER_STAGE_FRAGMENT:
    return "Pixel";
  case rtsr::RTSR_SHADER_STAGE_COMPUTE:
    return "Compute";
  case rtsr::RTSR_SHADER_STAGE_RAY_TRACING_RAYGEN:
    return "Ray generation";
  case rtsr::RTSR_SHADER_STAGE_RAY_TRACING_ANY_HIT:
    return "Any hit";
  case rtsr::RTSR_SHADER_STAGE_RAY_TRACING_CLOSEST_HIT:
    return "Closest hit";
  case rtsr::RTSR_SHADER_STAGE_RAY_TRACING_MISS:
    return "Miss";
  case rtsr::RTSR_SHADER_STAGE_RAY_TRACING_INTERSECTION:
    return "Intersection";
  default:
    return LB::UNKNOWN;
  }
}

const char* PipelineTypeText(rtsr::RTSR_PIPELINE_TYPE type) {
  switch (type) {
  case rtsr::RTSR_PIPELINE_TYPE_GRAPHICS:
    return "Graphics";
  case rtsr::RTSR_PIPELINE_TYPE_COMPUTE:
    return "Compute";
  case rtsr::RTSR_PIPELINE_TYPE_RAY_TRACING:
    return "Ray tracing";
  default:
    return LB::UNKNOWN;
  }
}

const char* BytecodeTypeText(rtsr::RTSR_BYTECODE_TYPE type) {
  switch (type) {
  case rtsr::RTSR_BYTECODE_TYPE_SPIRV:
    return "SPIR-V";
  case rtsr::RTSR_BYTECODE_TYPE_DXBC:
    return "DXBC";
  case rtsr::RTSR_BYTECODE_TYPE_DXIL:
    return "DXIL";
  default:
    return LB::UNKNOWN;
  }
}

const char* ApiText(rtsr::RTSR_API api) {
  switch (api) {
  case rtsr::RTSR_API_VULKAN_1_0:
    return "Vulkan 1.0";
  case rtsr::RTSR_API_VULKAN_1_1:
    return "Vulkan 1.1";
  case rtsr::RTSR_API_VULKAN_1_2:
    return "Vulkan 1.2";
  case rtsr::RTSR_API_VULKAN_1_3:
    return "Vulkan 1.3";
  case rtsr::RTSR_API_DX12:
    return "DirectX 12";
  default:
    return LB::UNKNOWN;
  }
}

std::string HashText(rtsr::RTSR_HASH hash) {
  std::ostringstream oss;
  oss << std::uppercase << std::hex << hash;
  return oss.str();
}

std::string ShaderModelText(size_t version) {
  if (version == 0) {
    return LB::NOT_AVAILABLE;
  }
  return std::to_string(version / 10) + "." + std::to_string(version % 10);
}

std::optional<rtsr::RTSR_SHADER_STAGE> StageFromText(std::string_view text) {
  return FromText(text, rtsr::RTSR_SHADER_STAGE_UNKNOWN,
                  rtsr::RTSR_SHADER_STAGE_RAY_TRACING_INTERSECTION, StageText);
}

std::optional<rtsr::RTSR_PIPELINE_TYPE> PipelineTypeFromText(std::string_view text) {
  return FromText(text, rtsr::RTSR_PIPELINE_TYPE_UNKNOWN, rtsr::RTSR_PIPELINE_TYPE_RAY_TRACING,
                  PipelineTypeText);
}

std::optional<rtsr::RTSR_BYTECODE_TYPE> BytecodeTypeFromText(std::string_view text) {
  return FromText(text, rtsr::RTSR_BYTECODE_TYPE_UNKNOWN, rtsr::RTSR_BYTECODE_TYPE_DXIL,
                  BytecodeTypeText);
}

std::optional<rtsr::RTSR_API> ApiFromText(std::string_view text) {
  return FromText(text, rtsr::RTSR_API_UNKNOWN, rtsr::RTSR_API_DX12, ApiText);
}

std::optional<rtsr::RTSR_HASH> HashFromText(std::string_view text) {
  // Sixteen digits are all a 64-bit hash has.
  if (text.size() > 16) {
    return std::nullopt;
  }
  return NumberFromText<rtsr::RTSR_HASH>(text, 16);
}

bool CanBeginHash(std::string_view text) {
  return text.size() >= 8 && text.size() <= 16 &&
         std::all_of(text.begin(), text.end(),
                     [](unsigned char c) { return std::isxdigit(c) != 0; });
}

bool HashBeginsWith(rtsr::RTSR_HASH hash, std::string_view text) {
  const std::string written = HashText(hash);
  return text.size() <= written.size() && std::equal(text.begin(), text.end(), written.begin(),
                                                     [](unsigned char a, unsigned char b) {
                                                       return std::toupper(a) == std::toupper(b);
                                                     });
}

std::optional<size_t> ShaderModelFromText(std::string_view text) {
  const size_t dot = text.find('.');
  if (dot == std::string_view::npos) {
    return std::nullopt;
  }
  const auto major = NumberFromText<size_t>(text.substr(0, dot), 10);
  const auto minor = NumberFromText<size_t>(text.substr(dot + 1), 10);
  if (!major.has_value() || !minor.has_value() || *major > 99 || *minor > 9) {
    return std::nullopt;
  }
  // Only the spelling ShaderModelText has for it, which rules out padding.
  const size_t version = *major * 10 + *minor;
  if (version == 0 || ShaderModelText(version) != text) {
    return std::nullopt;
  }
  return version;
}

std::string ToLower(std::string text) {
  std::transform(text.begin(), text.end(), text.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return text;
}

std::string TimeText(std::time_t time, const char* format, bool utc) {
  std::tm parts{};
  if (utc) {
    gmtime_s(&parts, &time);
  } else {
    localtime_s(&parts, &time);
  }
  char text[32]{};
  std::strftime(text, sizeof(text), format, &parts);
  return text;
}

} // namespace gits::gui
