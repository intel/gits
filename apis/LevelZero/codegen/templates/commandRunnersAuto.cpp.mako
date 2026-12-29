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
//
// A command that submits work to a queue or immediate list in synchronous or default mode
// calls the driver in a thread of its own, and the layers get it after the call where it
// returned in the stream (see blockingCallService.h). Its arguments are resolved into memory
// that lives as long as the call.

#include "commandRunnersAuto.h"

#include "allocationMapService.h"
#include "blockingCallService.h"
#include "commandIdMapService.h"
#include "handleMapService.h"
#include "imageService.h"
#include "ipcHandleMapService.h"
#include "layerAuto.h"
#include "playerManager.h"
#include "replayArgumentResolver.h"
#include "replayArguments.h"
#include "zeDispatchAuto.h"

#include <cstdint>
#include <memory>
#include <utility>

namespace gits::levelzero {
<%def name="replay_body(replay)">\
% if replay.handle_updates:
  if (manager.ExecuteCommands()) {
% for line in replay.handle_updates:
    ${line}
% endfor
  }
% endif
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
% for line in replay.before_call:
    ${line}
% endfor
% if replay.blocking_target:
    if (BlockingCallService::Get().Blocks(${replay.blocking_target})) {
      BlockingCallService::Get().Called(
          command.GetName(), command.m_ThreadId, command.m_Key,
          [=] { call->Command.m_Return.Value = ${replay.call}; },
          [call] {
            for (Layer* layer : PlayerManager::Get().GetPostLayers()) {
              layer->Post(call->Command);
            }
          });
      return;
    }
% endif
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
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
</%def>

% for cmd in commands:
<% replay = replays.get(cmd.name) %>\
% if replay is not None and replay.blocking_target:
namespace {

void Replay(const std::shared_ptr<BlockingCall<${cmd.name}Command>>& call) {
  ${cmd.name}Command& command = call->Command;
  ReplayArgumentResolver& resolver = call->Resolver;
  auto& manager = PlayerManager::Get();
${replay_body(replay)}\
}

} // namespace

void ${cmd.name}Runner::Run() {
  CheckDecoded();
  Replay(std::make_shared<BlockingCall<${cmd.name}Command>>(std::move(command)));
}
% else:
void ${cmd.name}Runner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
% if replay is None:
  // Not replayed yet: the command ${not_replayed[cmd.name]}.
  if (manager.ExecuteCommands()) {
    ThrowNotReplayed();
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
% else:
  ReplayArgumentResolver resolver;
${replay_body(replay)}\
% endif
}
% endif

% endfor
} // namespace gits::levelzero
