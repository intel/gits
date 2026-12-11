// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The handle types of the OpenCL API, numbered (see codegen/generator_layer_interface.py).
// The mapping between handles and keys keeps the handles of each type apart by these
// numbers (see handleMapService.h).

#pragma once

#include "clTypes.h"

#include <cstddef>

namespace gits::opencl {

// Number of handle types.
inline constexpr std::size_t HANDLE_TYPE_COUNT = ${len(handle_types)};

// Index of the handle type T, in [0, HANDLE_TYPE_COUNT). Not defined for any other type,
// so that asking for the index of one does not compile.
template <typename T>
constexpr std::size_t HandleTypeIndex();

% for index, name in enumerate(handle_types):
template <>
constexpr std::size_t HandleTypeIndex<${name}>() {
  return ${index};
}
% endfor

} // namespace gits::opencl
