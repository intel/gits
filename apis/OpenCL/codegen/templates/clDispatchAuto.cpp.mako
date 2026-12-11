// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

#include "clDispatchAuto.h"

#include "driverExports.h"
#include "log.h"

#include <mutex>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>

namespace gits::opencl {

OpenCLDispatchTable g_DispatchTable;

namespace {
<% routed_commands = [c for c in commands if routes[c.name]] %>\

// Functions obtained from drivers, for the commands that are routed by the driver of an
// object.
struct DriverFunctionTable {
% for guard, group in group_by_platform_guard(routed_commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
  DriverFunctions ${cmd.name};
% endfor
% if guard:
#endif
% endif
% endfor
};

DriverFunctionTable g_DriverFunctions;

// Looks the library command `name` up among the exports of the real OpenCL library. A miss
// is not cached, so the next call of the command looks again, and is reported once per
// command.
void* ResolveLibraryFunction(const char* name) {
  void* real = dispatch::GetDriverExport(name);
  if (real == nullptr) {
    static std::mutex warningMutex;
    static std::unordered_set<std::string> alreadyWarnedNames;
    const std::lock_guard lock(warningMutex);
    if (alreadyWarnedNames.insert(name).second) {
      LOG_WARNING << "OpenCL function " << name
                  << " is unavailable: the OpenCL library does not export it and it was not "
                     "obtained through clGetExtensionFunctionAddress or "
                     "clGetExtensionFunctionAddressForPlatform. Calls to it fail with "
                     "${unavailable_error}.";
    }
  }
  return real;
}

% for guard, group in group_by_platform_guard(routed_commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
% if cmd.name in custom_routes:
${cmd.return_value.type} CL_API_CALL RouteToDriver_${cmd.name}(${param_declarations(cmd)}) {
  return CustomRoute_${cmd.name}(${custom_route_arguments(cmd)});
}

<% continue %>\
% endif
<% key = routes[cmd.name] %>\
${cmd.return_value.type} CL_API_CALL RouteToDriver_${cmd.name}(${param_declarations(cmd)}) {
  const DriverFunctionLookup ${driver_lookup} = FindDriverFunction(
      "${cmd.name}", g_DriverFunctions.${cmd.name}, ${key.expression},
      {${key.null_error}, "${key.null_error}"});
  if (${driver_lookup}.Function == nullptr) {
% for statement in unroutable_statements[cmd.name]:
    ${statement}
% endfor
  }
  return reinterpret_cast<OpenCLDispatchTable::${cmd.name}Ptr>(${driver_lookup}.Function)(
      ${param_names(cmd)});
}

% endfor
% if guard:
#endif

% endif
% endfor
} // namespace

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
${cmd.return_value.type} CL_API_CALL ResolveAndCall_${cmd.name}(${param_declarations(cmd)}) {
% if routes[cmd.name]:
  auto ${real_function} = reinterpret_cast<OpenCLDispatchTable::${cmd.name}Ptr>(
      dispatch::GetDriverExport("${cmd.name}"));
  if (${real_function} == nullptr) {
    ${real_function} = &RouteToDriver_${cmd.name};
  }
% else:
  auto ${real_function} = reinterpret_cast<OpenCLDispatchTable::${cmd.name}Ptr>(
      ResolveLibraryFunction("${cmd.name}"));
  if (${real_function} == nullptr) {
% for statement in unavailable_statements[cmd.name]:
    ${statement}
% endfor
  }
% endif
  OpenCLDispatchTable::${cmd.name}Ptr ${resolve_thunk} = &ResolveAndCall_${cmd.name};
  g_DispatchTable.${cmd.name}.compare_exchange_strong(${resolve_thunk}, ${real_function});
  return ${real_function}(${param_names(cmd)});
}

% endfor
% if guard:
#endif

% endif
% endfor
namespace {

// Stores `function` in `slot` if the slot still holds its resolve-thunk, and returns the
// function the slot holds afterwards.
template <typename Function>
void* BindSlot(std::atomic<Function>& slot, Function resolveThunk, void* function) {
  Function expected = resolveThunk;
  if (slot.compare_exchange_strong(expected, reinterpret_cast<Function>(function))) {
    return function;
  }
  return reinterpret_cast<void*>(expected);
}

const std::unordered_map<std::string_view, CommandBinding>& GetCommandBindings() {
  static const std::unordered_map<std::string_view, CommandBinding> commandBindings = {
% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
% if routes[cmd.name]:
      {"${cmd.name}", CommandBinding(g_DriverFunctions.${cmd.name})},
% else:
      {"${cmd.name}",
       CommandBinding([](void* function) {
         return BindSlot(g_DispatchTable.${cmd.name}, &ResolveAndCall_${cmd.name}, function);
       })},
% endif
% endfor
% if guard:
#endif
% endif
% endfor
  };
  return commandBindings;
}

} // namespace

const CommandBinding* FindCommandBinding(const char* name) {
  const auto& commandBindings = GetCommandBindings();
  const auto it = commandBindings.find(name);
  return it == commandBindings.end() ? nullptr : &it->second;
}

} // namespace gits::opencl
