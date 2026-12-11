// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// Trampolines for the intercepted OpenCL commands (see codegen/generator_interceptor.py).
// Each one logs its name and forwards the call through the dispatch table (see
// clDispatchAuto.h), whose members are always callable: a member holds the real function,
// a route to the function of the driver a call is for, or a thunk that resolves either.
// On Windows the trampolines are exported through the generated interceptorAuto.def.
//
// Each definition is checked by the compiler against the declaration of the same command
// in the Khronos headers or in clSupplementaryAuto.h, all of which clTypes.h includes.

#include "clDispatchAuto.h"
#include "clTypes.h"
#include "interceptorExports.h"
#include "logging.h"

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
CL_INTERCEPTOR_EXPORT ${cmd.return_value.type} CL_API_CALL ${cmd.name}(${param_declarations(cmd)}) {
  gits::opencl::LogCommandName("${cmd.name}");
  return gits::opencl::g_DispatchTable.${cmd.name}.load(std::memory_order_acquire)(
      ${param_names(cmd)});
}

% endfor
% if guard:
#endif

% endif
% endfor
