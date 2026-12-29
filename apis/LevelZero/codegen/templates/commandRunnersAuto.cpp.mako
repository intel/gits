// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The runners of the Level Zero commands enabled for capture (see codegen/generator_player.py).
// A runner gives its command to the layers of the player as a wrapper of the recorder gives
// it to those of the recorder: before the driver is called and after it returned.
//
// When the player executes commands (Common.Player.Execute), a runner calls the driver
// through the dispatch table (see zeDispatchAuto.h) with the arguments of the stream. The
// objects among them get the handles they have in the player, the structures and arrays are
// copied into memory the driver may write (see replayArguments.h), and the objects the
// command creates or finds take the keys the stream gives them. What the driver wrote takes
// the place of what the stream holds, so the layers after the call see the replay.
// Otherwise the runner calls no driver.

#include "commandRunnersAuto.h"

#include "allocationMapService.h"
#include "commandIdMapService.h"
#include "handleMapService.h"
#include "imageService.h"
#include "layerAuto.h"
#include "playerManager.h"
#include "replayArgumentResolver.h"
#include "replayArguments.h"
#include "zeDispatchAuto.h"

#include <cstdint>

namespace gits::levelzero {

% for cmd in commands:
<% replay = replays.get(cmd.name) %>\
void ${cmd.name}Runner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
% if replay is None:
  // Not replayed yet: the command ${not_replayed[cmd.name]}.
  if (manager.ExecuteCommands()) {
    ThrowNotReplayed();
  }
% else:
  ReplayArgumentResolver resolver;
% if replay.handle_updates:
  if (manager.ExecuteCommands()) {
% for line in replay.handle_updates:
    ${line}
% endfor
  }
% endif
% endif
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
% if replay is not None:
  if (manager.ExecuteCommands()) {
% for line in replay.before_call:
    ${line}
% endfor
    command.m_Return.Value = ${replay.call};
% for line in replay.after_call:
    ${line}
% endfor
% if replay.after_success:
    if (${replay.succeeded}) {
% for line in replay.after_success:
      ${line}
% endfor
    }
% endif
% if replay.after_failure:
    if (${replay.failed_with_outputs}) {
% for line in replay.after_failure:
      ${line}
% endfor
    }
% endif
  }
% endif
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

% endfor
} // namespace gits::levelzero
