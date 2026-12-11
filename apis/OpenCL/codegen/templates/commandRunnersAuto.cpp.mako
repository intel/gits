// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The runners of the OpenCL commands enabled for capture (see codegen/generator_player.py),
// except those written by hand in commandRunnersCustom.cpp. A runner gives its command to
// the layers of the player as a wrapper of the recorder gives it to those of the recorder:
// before the driver is called and after it returned.
//
// When the player executes commands (Common.Player.Execute), a runner calls the driver
// through the dispatch table (see clDispatchAuto.h) with the arguments of the stream. It
// gives the objects among them the handles they have in the player and passes memory of
// its own for what the command writes (see replayArguments.h). What the driver returned
// takes the place of what the stream holds, so the layers after the call see the replay.
// Otherwise the runner calls no driver.

#include "commandRunnersAuto.h"

#include "clDispatchAuto.h"
#include "layerAuto.h"
#include "playerManager.h"
#include "replayArguments.h"
#include "skippedCommand.h"

namespace gits::opencl {

<% generated_commands = [c for c in commands if c.name not in custom_runners] %>\
% for guard, group in group_by_platform_guard(generated_commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
<% replay = replays.get(cmd.name) %>\
void ${cmd.name}Runner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
% if replay is None:
  if (manager.ExecuteCommands()) {
    ThrowNotReplayed();
  }
% elif replay.handle_updates:
  if (manager.ExecuteCommands()) {
% for line in replay.handle_updates:
    ${line}
% endfor
  }
% endif
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
% if replay is not None:
<% real_function = f'g_DispatchTable.{cmd.name}.load(std::memory_order_acquire)' %>\
  if (manager.ExecuteCommands()) {
% for line in replay.before_call:
    ${line}
% endfor
% if cmd.return_value.type == 'void':
    ${real_function}(${replay.argument_lines});
% elif replay.skipped_call:
    if (command.m_Skip) {
      command.m_Return.Value = ${replay.skipped_call};
    } else {
      command.m_Return.Value = ${real_function}(${replay.argument_lines});
    }
% else:
    command.m_Return.Value = ${real_function}(${replay.argument_lines});
% endif
% for line in replay.after_call:
    ${line}
% endfor
% if replay.after_success:
    if (${replay.succeeded}) {
% for line in replay.after_success:
      ${line}
% endfor
% if replay.after_failure:
    } else {
% for line in replay.after_failure:
      ${line}
% endfor
% endif
    }
% endif
  }
% endif
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

% endfor
% if guard:
#endif

% endif
% endfor
} // namespace gits::opencl
