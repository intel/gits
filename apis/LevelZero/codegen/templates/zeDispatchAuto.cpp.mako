// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

#include "zeDispatchAuto.h"

#include "loaderExports.h"
#include "log.h"

#include <mutex>
#include <string>
#include <unordered_set>

namespace gits::levelzero {

LevelZeroDispatchTable g_DispatchTable;

namespace {

// Looks the command `name` up among the exports of the real loader. A miss is not cached,
// so the next call of the command looks again, and is reported once per command.
void* ResolveLoaderFunction(const char* name) {
  void* real = dispatch::GetLoaderExport(name);
  if (real == nullptr) {
    static std::mutex warningMutex;
    static std::unordered_set<std::string> alreadyWarnedNames;
    const std::lock_guard lock(warningMutex);
    if (alreadyWarnedNames.insert(name).second) {
      LOG_WARNING << "Level Zero function " << name
                  << " is unavailable: the Level Zero loader does not export it. Calls to it "
                     "fail.";
    }
  }
  return real;
}

} // namespace

% for cmd in commands:
${cmd.return_type} ZE_APICALL ResolveAndCall_${cmd.name}(${param_declarations(cmd)}) {
  auto ${real_function} = reinterpret_cast<LevelZeroDispatchTable::${cmd.name}Ptr>(
      ResolveLoaderFunction("${cmd.name}"));
  if (${real_function} == nullptr) {
    return ${unavailable_values[cmd.name]};
  }
  LevelZeroDispatchTable::${cmd.name}Ptr ${resolve_thunk} = &ResolveAndCall_${cmd.name};
  g_DispatchTable.${cmd.name}.compare_exchange_strong(${resolve_thunk}, ${real_function});
  return ${real_function}(${param_names(cmd)});
}

% endfor
} // namespace gits::levelzero
