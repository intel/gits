// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// Flat dispatch table holding one real function pointer per Level Zero command of the ze,
// zet, zes and zer namespaces. There is a single global instance, `g_DispatchTable`.
//
// Each member starts out pointing at its own generated resolve-thunk (see
// zeDispatchAuto.cpp). The first call through a member asks the binary owning the table for
// the real function of the command (see realFunctions.h) and overwrites the member with the
// result, so every later call goes straight to the real function. The real functions are
// those of the Level Zero loader, which sends a call to the driver owning the handles passed
// in.
//
// A command without a real function, as an older loader lacks newer ones, fails the way the
// loader fails a command the driver lacks: it returns ${unavailable_result}, or the value the
// specification states for failure if it does not return ze_result_t.
//
// The table is an object library linked into each binary that calls the real loader. Each
// such binary has its own table and supplies dispatch::GetRealFunction (see
// realFunctions.h).

#pragma once

#include "zeTypes.h"

#include <atomic>

namespace gits::levelzero {

% for cmd in commands:
${cmd.return_type} ZE_APICALL ResolveAndCall_${cmd.name}(${param_declarations(cmd)});
% endfor

struct LevelZeroDispatchTable {
% for cmd in commands:
  using ${cmd.name}Ptr = ${cmd.return_type}(ZE_APICALL*)(${param_types(cmd)});
  std::atomic<${cmd.name}Ptr> ${cmd.name}{&ResolveAndCall_${cmd.name}};
% endfor
};

extern LevelZeroDispatchTable g_DispatchTable;

} // namespace gits::levelzero
