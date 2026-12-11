// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// Trampolines for the intercepted OpenCL commands (see codegen/generator_interceptor.py).
// Each one forwards the call to the recorder's wrapper of the command, which it obtains
// on its first call (see interceptorCustom.h). On Windows the trampolines are exported
// through the generated interceptorAuto.def.
//
// Each definition is checked by the compiler against the declaration of the same command
// in the Khronos headers or in clSupplementaryAuto.h, all of which clTypes.h includes.

#include "clTypes.h"
#include "interceptorExports.h"
#include "interceptorCustom.h"

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
CL_INTERCEPTOR_EXPORT ${cmd.return_value.type} CL_API_CALL ${cmd.name}(${param_declarations(cmd)}) {
  static const auto wrapper = reinterpret_cast<decltype(&${cmd.name})>(
      gits::opencl::GetRecorderWrapper("${cmd.name}"));
  return wrapper(${param_names(cmd)});
}

% endfor
% if guard:
#endif

% endif
% endfor
