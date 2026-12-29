// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// Creates the runner of a command of a stream from the identifier of the command. The class
// is declared by hand in player/include/levelZeroCommandFactory.h. The commands that the
// streams of all APIs share, such as markers, are not handled here: the factory of the
// player (playerLib/streamPlayer.cpp) creates their runners.

#include "levelZeroCommandFactory.h"

#include "blockingCallReturnedRunner.h"
#include "commandIdsAuto.h"
#include "commandRunnersAuto.h"
#include "memoryUpdateRunner.h"
#include "unsupportedCommandRunner.h"

namespace gits::levelzero {

namespace {

CommandRunnerBase* NewRunner(CommandId id) {
  switch (id) {
  // Written by hand, see player/include/unsupportedCommandRunner.h,
  // player/include/memoryUpdateRunner.h and player/include/blockingCallReturnedRunner.h.
  case CommandId::ID_META_UNSUPPORTED_COMMAND:
    return new UnsupportedCommandRunner();
  case CommandId::ID_META_MEMORY_UPDATE:
    return new MemoryUpdateRunner();
  case CommandId::ID_META_BLOCKING_CALL_RETURNED:
    return new BlockingCallReturnedRunner();
% for cmd in commands:
  case CommandId::${command_id_name(cmd)}:
    return new ${cmd.name}Runner();
% endfor
  default:
    return nullptr;
  }
}

} // namespace

stream::CommandRunner* LevelZeroCommandFactory::CreateCommand(unsigned id) {
  return NewRunner(static_cast<CommandId>(id));
}

} // namespace gits::levelzero
