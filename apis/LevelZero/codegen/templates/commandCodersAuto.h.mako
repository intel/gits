// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The layout of the Level Zero commands in a stream (see commandCodersAuto.cpp).

#pragma once

#include "argumentCoders.h"
#include "commandsAuto.h"

#include <cstdint>

namespace gits::levelzero {

% for cmd in commands:
uint64_t GetSize(const ${cmd.name}Command& command);
void Encode(const ${cmd.name}Command& command, char* dest);
void Decode(DecodeCursor& src, ${cmd.name}Command& command);

% endfor
} // namespace gits::levelzero
