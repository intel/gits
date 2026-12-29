// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <cstdint>

namespace gits {
namespace stream {

enum class ApiId {
  ID_COMMON = 0,
  ID_OPENGL_LEGACY = 1,     // no longer supported, identifies old streams
  ID_GL_HELPER_TOKENS = 2,  // no longer supported, identifies old streams
  ID_WGL = 3,               // no longer supported, identifies old streams
  ID_GLX = 5,               // no longer supported, identifies old streams
  ID_EGL = 6,               // no longer supported, identifies old streams
  ID_OPENCL_LEGACY = 7,     // no longer supported, identifies old streams
  ID_VULKAN_LEGACY = 10,    // no longer supported, identifies old streams
  ID_LEVELZERO_LEGACY = 11, // no longer supported, identifies old streams
  ID_OCLOC = 12,            // no longer supported, identifies old streams
  ID_DIRECTX = 13,
  ID_VULKAN = 14,
  ID_OPENGL = 15,
  ID_OPENCL = 16,
  ID_LEVELZERO = 17,
};

inline ApiId ExtractApiIdentifier(unsigned commandId) {
  return static_cast<stream::ApiId>(commandId / 0x10000);
}

enum class CommonCommandId {
  ID_INIT_START = 1,
  ID_INIT_END = 2,
  ID_FRAME_END = 4,
  ID_MARKER_UINT64 = 12,
};

// Payload values for ID_MARKER_UINT64; match MarkerUInt64Command::Value in DirectX/Vulkan.
enum class MarkerUInt64Value : uint64_t {
  NONE = 0x10000 + 1,
  STATE_RESTORE_OBJECTS_BEGIN,
  STATE_RESTORE_OBJECTS_END,
  STATE_RESTORE_RTAS_BEGIN,
  STATE_RESTORE_RTAS_END,
  STATE_RESTORE_RESOURCES_BEGIN,
  STATE_RESTORE_RESOURCES_END,
  GPU_EXECUTION_BEGIN,
  GPU_EXECUTION_END
};

} // namespace stream
} // namespace gits
