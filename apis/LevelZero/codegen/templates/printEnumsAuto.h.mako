// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The names of the values of every enumeration of the Level Zero specification, for the
// trace (see layers/trace and codegen/generator_trace.py). A value with several names is
// printed with the first.

#pragma once

#include "zeTypes.h"

#include <cstdint>

namespace gits::levelzero {

struct EnumName {
  int64_t Value;
  const char* Name;
};

% for table in enum_tables:
inline constexpr EnumName ${table.constant}[] = {
% for value in table.values:
    {static_cast<int64_t>(${value}), "${value}"},
% endfor
};
% endfor

} // namespace gits::levelzero
