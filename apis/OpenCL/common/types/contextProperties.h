// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"

#include <cstddef>
#include <cstdint>

namespace gits::opencl {

// The platform that CL_CONTEXT_PLATFORM names in a list of context properties, or null if
// the list is null or names none. The list holds names and values and ends with the name
// zero. No more than `count` of its elements are read: a list an application passes has
// only its terminator, a list held as a copy also has a size.
inline cl_platform_id PlatformOfContextProperties(const cl_context_properties* properties,
                                                  size_t count = SIZE_MAX) noexcept {
  if (properties == nullptr) {
    return nullptr;
  }
  for (size_t i = 0; i + 1 < count && properties[i] != 0; i += 2) {
    if (properties[i] == CL_CONTEXT_PLATFORM) {
      return reinterpret_cast<cl_platform_id>(properties[i + 1]);
    }
  }
  return nullptr;
}

// Whether the element at `index` of a list of context properties is the value of
// CL_CONTEXT_PLATFORM, a platform.
inline bool IsContextPlatformValue(const cl_context_properties* properties, size_t index) noexcept {
  return index % 2 == 1 && properties[index - 1] == CL_CONTEXT_PLATFORM;
}

} // namespace gits::opencl
