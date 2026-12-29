// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// Trampolines for the Level Zero commands (see codegen/generator_interceptor.py). Each one
// forwards the call to the recorder's wrapper of the command, which it obtains on its first
// call (see interceptorCustom.h). On Windows the trampolines are exported through the
// generated interceptorAuto.def.
//
// Each definition is checked by the compiler against the declaration of the same command
// in the Level Zero headers, which zeTypes.h includes.

#include "zeTypes.h"
#include "interceptorExports.h"
#include "interceptorCustom.h"

% for cmd in commands:
ZE_INTERCEPTOR_EXPORT ${cmd.return_type} ZE_APICALL ${cmd.name}(${param_declarations(cmd)}) {
  static const auto wrapper = reinterpret_cast<decltype(&${cmd.name})>(
      gits::levelzero::GetRecorderWrapper("${cmd.name}"));
  return wrapper(${param_names(cmd)});
}

% endfor
