// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The recorder's wrappers of the Level Zero commands (see codegen/generator_recorder.py),
// except those written by hand in recorderWrappersCustom.cpp. A wrapper stands in for the
// real function of its command: the interceptor forwards the calls of the application to
// it, and the application gets it in place of an extension function it asks for.
//
// Each one logs its name and forwards the call through the dispatch table (see
// zeDispatchAuto.h), whose members are always callable.
//
// The table at the end checks each wrapper against the declaration of its command in the
// Level Zero headers, which zeTypes.h includes.

#include "recorderWrappers.h"

#include "zeDispatchAuto.h"
#include "zeTypes.h"

#include <iterator>
#include <string_view>
#include <unordered_map>

namespace gits::levelzero {

namespace {

% for cmd in commands:
${cmd.return_type} ZE_APICALL Wrapper_${cmd.name}(${param_declarations(cmd)}) noexcept {
  return InvokeRecorderOrDie("${cmd.name}", [&] {
    LogCommandName("${cmd.name}");
    return g_DispatchTable.${cmd.name}.load(std::memory_order_acquire)(${param_names(cmd)});
  });
}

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
% for cmd in commands:
      {"${cmd.name}", CheckedWrapper<decltype(&::${cmd.name})>(&Wrapper_${cmd.name})},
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

} // namespace gits::levelzero
