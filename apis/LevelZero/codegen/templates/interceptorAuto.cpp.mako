// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The functions the interceptor exports in place of the Level Zero loader (see
// codegen/generator_interceptor.py). On Windows the generated interceptorAuto.def exports
// them.
//
// Each command of the specification forwards the call to the recorder's wrapper of the
// command, and each function of the loader itself to the real loader; both are obtained on
// the first call (see interceptorCustom.h). A loader function the real loader lacks returns
// ${unavailable_result}, or nothing, as a function the driver lacks does.
//
// The functions filling a table of function pointers fill it through the real loader and
// then replace each member the caller's version of the table has, and the loader filled,
// with the interceptor's export of the same command.
//
// While the process is ending every function returns at once, without the recorder or the
// real loader: ${teardown_result} or the value of failure the specification states.
//
// Each definition is checked by the compiler against the declaration of the same function
// in the Level Zero headers, which zeTypes.h includes.

#include "zeTypes.h"
#include "interceptorExports.h"
#include "interceptorCustom.h"

// Commands of the specification.

% for cmd in commands:
ZE_INTERCEPTOR_EXPORT ${cmd.return_type} ZE_APICALL ${cmd.name}(${param_declarations(cmd)}) {
  if (gits::levelzero::IsProcessEnding()) {
    ${teardown_returns[cmd.name]}
  }
  static const auto wrapper = reinterpret_cast<decltype(&${cmd.name})>(
      gits::levelzero::GetRecorderWrapper("${cmd.name}"));
  return wrapper(${param_names(cmd)});
}

% endfor
// Functions of the loader itself.

% for function in loader_functions:
ZE_INTERCEPTOR_EXPORT ${function.return_type} ZE_APICALL ${function.name}(${param_declarations(function)}) {
  if (gits::levelzero::IsProcessEnding()) {
    ${teardown_returns[function.name]}
  }
  static const auto realFunction = reinterpret_cast<decltype(&${function.name})>(
      gits::levelzero::GetRealLoaderFunction("${function.name}"));
  if (realFunction == nullptr) {
    ${unavailable_returns[function.name]}
  }
  return realFunction(${param_names(function)});
}

% endfor
// Functions filling the tables of function pointers.

% for table in tables:
ZE_INTERCEPTOR_EXPORT ze_result_t ZE_APICALL ${table.export}(ze_api_version_t version, ${table.type}* pDdiTable) {
  if (gits::levelzero::IsProcessEnding()) {
    return ${teardown_result};
  }
  static const auto realFunction = reinterpret_cast<decltype(&${table.export})>(
      gits::levelzero::GetRealLoaderFunction("${table.export}"));
  if (realFunction == nullptr) {
    return ${unavailable_result};
  }
  const ze_result_t result = realFunction(version, pDdiTable);
  if (result != ZE_RESULT_SUCCESS) {
    return result;
  }
% for (major, minor), entries in table.entries_by_version():
  if (version >= ZE_MAKE_VERSION(${major}, ${minor})) {
% for entry in entries:
    gits::levelzero::ReplaceTableMember(pDdiTable->${entry.member}, &::${entry.command.name});
% endfor
  }
% endfor
  return result;
}

% endfor
