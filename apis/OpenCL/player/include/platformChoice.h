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
#include <optional>
#include <vector>

namespace gits::opencl {

// The rule the player chooses the platforms of the replay by without
// OpenCL.Player.PlatformOverride. `types` has the CL_DEVICE_TYPE of all devices of each platform
// of the replay together, in the order clGetPlatformIDs returns them.

// The first platform that has a device of `type`.
inline std::optional<size_t> PlatformWithDevice(const std::vector<cl_device_type>& types,
                                                cl_device_type type) {
  for (size_t i = 0; i < types.size(); ++i) {
    if ((types[i] & type) != 0) {
      return i;
    }
  }
  return std::nullopt;
}

// The platform the platform at `place` in what clGetPlatformIDs returned in the stream is
// replayed on: the platform at the same place. For a place the replay lacks, the first platform
// with a GPU device, as the legacy OpenCL player chose, or the last platform without one.
inline std::optional<size_t> DefaultPlatform(const std::vector<cl_device_type>& types,
                                             size_t place) {
  if (types.empty()) {
    return std::nullopt;
  }
  if (place < types.size()) {
    return place;
  }
  return PlatformWithDevice(types, CL_DEVICE_TYPE_GPU).value_or(types.size() - 1);
}

} // namespace gits::opencl
