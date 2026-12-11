// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The recorder's wrappers of the intercepted OpenCL commands (see
// codegen/generator_recorder.py), except those written by hand in
// recorderWrappersCustom.cpp. A wrapper stands in for the real function of its command:
// the interceptor forwards the calls of the application to it, and the application gets it
// in place of an extension function it asks for.
//
// Each one logs its name and forwards the call through the dispatch table (see
// clDispatchAuto.h), whose members are always callable: a member holds the real function,
// a route to the function of the driver a call is for, or a thunk that resolves either.
//
// The table at the end checks each wrapper against the declaration of its command in the
// Khronos headers or in clSupplementaryAuto.h, all of which clTypes.h includes.

#include "recorderWrappers.h"

#include "clDispatchAuto.h"
#include "clTypes.h"

#include <iterator>
#include <string_view>
#include <unordered_map>

namespace gits::opencl {

namespace {

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
${cmd.return_value.type} CL_API_CALL Wrapper_${cmd.name}(${param_declarations(cmd)}) noexcept {
  return CallOrDie("${cmd.name}", [&] {
    LogCommandName("${cmd.name}");
    return g_DispatchTable.${cmd.name}.load(std::memory_order_acquire)(${param_names(cmd)});
  });
}

% endfor
% if guard:
#endif

% endif
% endfor
} // namespace

void* GetGeneratedRecorderWrapper(const char* name) {
  // A braced map initializer would construct every key inline, which makes this function
  // very slow to compile.
  struct WrapperEntry {
    const char* Name;
    void* Wrapper;
  };
  static const WrapperEntry entries[] = {
% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
      {"${cmd.name}", CheckedWrapper<decltype(&::${cmd.name})>(&Wrapper_${cmd.name})},
% endfor
% if guard:
#endif
% endif
% endfor
  };
  static const std::unordered_map<std::string_view, void*> nameToWrapper = [] {
    std::unordered_map<std::string_view, void*> map;
    map.reserve(std::size(entries));
    for (const WrapperEntry& entry : entries) {
      map.emplace(entry.Name, entry.Wrapper);
    }
    return map;
  }();
  const auto it = nameToWrapper.find(name);
  return it == nameToWrapper.end() ? nullptr : it->second;
}

} // namespace gits::opencl
