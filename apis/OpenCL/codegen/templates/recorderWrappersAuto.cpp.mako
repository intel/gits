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
// When a stream is recorded, or a layer that needs none is enabled (see captureManager.h),
// a wrapper reserves the position of its call before it calls the driver and gives the call
// to the layers after the driver returned; with a stream, the last layer records it.
//
// The wrapper of a command that is enabled for capture (see codegen/command_support.py)
// records the command with its arguments. It copies what the command reads into the
// command class before the call and what the command wrote after it, gives the objects
// among the arguments their keys (see handleArgumentUpdaters.h), and passes the command to
// the layers of the capture manager, the last of which writes it to the stream. Before it
// copies memory of the host, it checks that the memory is not that of a device (see
// hostMemoryCheck.h). Before a command through which a device may read or write host or shared
// memory of unified shared memory, it records what the host wrote to that memory (see
// usmMemoryCapture.h). The wrapper of any other command records a marker with the name of the
// command (see unsupportedCommand.h). While a stream is recorded, the driver gets a callback of
// the recorder in place of one of the application (see applicationCallback.h).
//
// The table at the end checks each wrapper against the declaration of its command in the
// Khronos headers or in clSupplementaryAuto.h, all of which clTypes.h includes.

#include "recorderWrappers.h"

#include "applicationCallback.h"
#include "captureManager.h"
#include "clDispatchAuto.h"
#include "clTypes.h"
#include "commandsAuto.h"
#include "handleArgumentUpdaters.h"
#include "hostMemoryCheck.h"
#include "hostPtrMemoryCapture.h"
#include "imageQuery.h"
#include "includeDirectories.h"
#include "programBinaryCapture.h"
#include "unsupportedCommand.h"
#include "usmMemoryCapture.h"

#include <windows.h>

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
  return InvokeRecorderOrDie("${cmd.name}", [&] {
    LogCommandName("${cmd.name}");
    const auto realFunction = g_DispatchTable.${cmd.name}.load(std::memory_order_acquire);
<% checks = captures[cmd.name].host_memory_checks if cmd.enabled else () %>\
    if (!CaptureActive()${''.join(' || !' + check for check in checks)}) {
      return realFunction(${param_names(cmd)});
    }
% if cmd.enabled:
<% capture = captures[cmd.name] %>\
    CaptureManager& manager = CaptureManager::Get();
% for line in capture.before_key:
    ${line}
% endfor
% if capture.key_after_call:
    ${cmd.name}Command command(${capture.constructor_arguments});
% else:
    const uint64_t key = manager.CreateCommandKey();
    ${cmd.name}Command command(${capture.constructor_arguments});
    command.m_Key = key;
% endif
% for line in capture.before_call:
    ${line}
% endfor
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
% if cmd.return_value.type == 'void':
    realFunction(${capture.call_arguments});
% else:
    command.m_Return.Value = realFunction(${capture.call_arguments});
% endif
% if capture.key_after_call:
    command.m_Key = manager.CreateCommandKey();
% endif
% for line in capture.after_call:
    ${line}
% endfor
% if capture.after_success:
    if (${capture.succeeded}) {
% for line in capture.after_success:
      ${line}
% endfor
% if capture.after_failure:
    } else {
% for line in capture.after_failure:
      ${line}
% endfor
% endif
    }
% endif
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
% if capture.blocking_parameter:
    if (${capture.blocking_parameter} != CL_FALSE) {
      manager.RecordBlockingCallReturned(command);
    }
% elif capture.marks_return:
    manager.RecordBlockingCallReturned(command);
% endif
% if capture.after_layers:
    if (${capture.succeeded}) {
% for line in capture.after_layers:
      ${line}
% endfor
    }
% endif
% if cmd.return_value.type != 'void':
    return command.m_Return.Value;
% endif
% else:
<% callback = callbacks.get(cmd.name) %>\
    const uint64_t key = CaptureManager::Get().CreateCommandKey();
% if cmd.return_value.type == 'void':
    realFunction(${param_names(cmd)});
    ReportUnsupportedCommand("${cmd.name}", key);
% elif callback:
% for line in callback.before_call:
    ${line}
% endfor
    const auto result = realFunction(${callback.call_arguments(cmd)});
% for line in callback.after_call:
    ${line}
% endfor
    ReportUnsupportedCommand("${cmd.name}", key);
    return result;
% else:
    const auto result = realFunction(${param_names(cmd)});
    ReportUnsupportedCommand("${cmd.name}", key);
    return result;
% endif
% endif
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
