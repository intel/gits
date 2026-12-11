// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The layout of the OpenCL commands in a stream (see commandCodersAuto.cpp).

#pragma once

#include "argumentCoders.h"
#include "commandsAuto.h"

#include <cstdint>

namespace gits::opencl {

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
uint64_t GetSize(const ${cmd.name}Command& command);
void Encode(const ${cmd.name}Command& command, char* dest);
void Decode(const char* src, ${cmd.name}Command& command);

% endfor
% if guard:
#endif

% endif
% endfor
} // namespace gits::opencl
