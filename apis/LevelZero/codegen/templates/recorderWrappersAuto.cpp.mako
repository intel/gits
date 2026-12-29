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
// Each one forwards the call through the dispatch table (see zeDispatchAuto.h), whose members
// are always callable. When no stream is recorded and no layer wants the commands (see
// CaptureActive), that is all it does.
//
// The wrapper of a command that is enabled for capture (see codegen/command_support.py)
// captures the command with its arguments, unless no stream is recorded and no layer reads
// them (see CaptureManager::BuildsCommandArguments). It copies what the command reads into the
// command class before the call and what the command wrote after the call succeeded, or the
// outputs a command writes when it fails with some results (OUTPUTS_ON_FAILURE), gives
// the objects among the arguments their keys (see handleArgumentUpdaters.h), and passes the
// command to the layers of the capture manager, the last of which writes it to the stream
// when one is recorded. When one is, the wrapper of a command through which a device may use
// host or shared memory first records what the host wrote to the memory (see
// usmMemoryCapture.h). The wrapper of a command that submits work to a queue or an immediate
// command list in synchronous or default mode then marks where it returned
// (BlockingCallReturnedCommand). The wrapper of a command that imports a Windows handle
// another API exported gives the command the key of the export (see externalHandleCapture.h).
// The wrapper of any other command fails while a stream is recorded, and otherwise gives the
// layers a marker with the name of the command (see unsupportedCommand.h).
//
// The table at the end checks each wrapper against the declaration of its command in the
// Level Zero headers, which zeTypes.h includes.

#include "recorderWrappers.h"

#include "captureManager.h"
#include "commandsAuto.h"
#include "externalHandleCapture.h"
#include "handleArgumentUpdaters.h"
#include "recordingSession.h"
#include "unsupportedCommand.h"
#include "usmMemoryCapture.h"
#include "zeDispatchAuto.h"
#include "zeTypes.h"

#include <iterator>
#include <optional>
#include <span>
#include <string_view>
#include <unordered_map>

namespace gits::levelzero {

namespace {

% for cmd in commands:
<%
    capture = captures.get(cmd.name)
    guards = capture.recovery_state if capture else ()
    guard_types = ', '.join(t for t, _ in guards)
    guard_params = ', '.join(f'{t}& {name}' for t, name in guards)
%>\
${cmd.return_type} ZE_APICALL Wrapper_${cmd.name}(${param_declarations(cmd)}) noexcept {
% if guards:
  return InvokeRecorderOrDie<${guard_types}>("${cmd.name}", [&](${guard_params}) {
% else:
  return InvokeRecorderOrDie("${cmd.name}", [&] {
% endif
    const auto realFunction = g_DispatchTable.${cmd.name}.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(${param_names(cmd)});
    }
% if cmd.enabled:
    CaptureManager& manager = CaptureManager::Get();
    if (!manager.BuildsCommandArguments()) {
      ${cmd.name}Command command;
      command.m_ThreadId = CurrentThreadId();
% if not capture.key_after_call:
      command.m_Key = manager.CreateCommandKey();
% endif
      for (Layer* layer : manager.GetPreLayers()) {
        layer->Pre(command);
      }
      command.m_Return.Value = realFunction(${param_names(cmd)});
% if capture.key_after_call:
      command.m_Key = manager.CreateCommandKey();
% endif
      for (Layer* layer : manager.GetPostLayers()) {
        layer->Post(command);
      }
      return command.m_Return.Value;
    }
    // Whether this call goes to the stream, decided once so that its work before and after the
    // driver matches. A recorder a plugin closed early takes no more commands.
    [[maybe_unused]] const bool recording = manager.RecorderAcceptsCommands();
% if capture.blocking_target:
    const auto submissionMode = recording ? UsmSubmissionMode(${capture.blocking_target}) : std::nullopt;
% endif
% for line in capture.memory_declarations:
    ${line}
% endfor
% if capture.before_key:
    if (recording) {
% for line in capture.before_key:
      ${line}
% endfor
    }
% endif
    ${cmd.name}Command command(${capture.constructor_arguments});
% if capture.blocking_target:
    // Imported memory may be the only memory in use. Publish before taking the submission
    // lock or command key, including executions on queues whose mode is unknown.
    if (${'recording' if capture.blocking_target == 'hCommandQueue' else 'submissionMode'}) {
      stream::RecordingSession::Get().PublishHostWrites();
    }
    if (submissionMode == ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS) {
      manager.LockSubmission();
    }
% endif
% if not capture.key_after_call:
    command.m_Key = manager.CreateCommandKey();
% endif
% for line in capture.before_call:
    ${line}
% endfor
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
% if capture.wait_scope:
    const UsmWait usmWait = recording ? UsmBeforeWait(${capture.wait_scope}) : UsmWait{};
% elif capture.blocking_target and ('UsmCaptured', 'usmCaptured') in guards:
    if (!usmCaptured.Empty()) {
      usmCaptured.Submitting(UsmScopeOf(${capture.blocking_target}));
    }
% endif
    command.m_Return.Value = realFunction(${param_names(cmd)});
% if capture.blocking_target:
    manager.UnlockSubmission();
% endif
% if capture.key_after_call:
    command.m_Key = manager.CreateCommandKey();
% endif
% for line in capture.after_call:
    ${line}
% endfor
% if capture.after_success or capture.memory_after_success:
    if (${capture.succeeded}) {
% for line in capture.after_success:
      ${line}
% endfor
% if capture.memory_after_success:
      if (recording) {
% for line in capture.memory_after_success:
        ${line}
% endfor
      }
% endif
    }
% endif
% if capture.after_failure:
    if (${capture.failed_with_outputs}) {
% for line in capture.after_failure:
      ${line}
% endfor
    }
% endif
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
% if capture.blocking_target:
    if (submissionMode && *submissionMode != ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS) {
      manager.RecordBlockingCallReturned(command);
    }
% endif
    return command.m_Return.Value;
% else:
    RejectUnsupportedCommand("${cmd.name}");
    const uint64_t key = CaptureManager::Get().CreateCommandKey();
    const auto result = realFunction(${param_names(cmd)});
    ReportUnsupportedCommand("${cmd.name}", key);
    return result;
% endif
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
