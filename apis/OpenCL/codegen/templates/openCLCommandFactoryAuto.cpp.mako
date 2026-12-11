// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// Creates the runner of a command of a stream from the identifier of the command. The
// class is declared by hand in player/include/openCLCommandFactory.h. The commands that the
// streams of all APIs share, such as markers, are not handled here: the factory of the player
// (playerLib/streamPlayer.cpp) creates their runners.

#include "openCLCommandFactory.h"

#include "commandIdsAuto.h"
#include "blockingCallReturnedRunner.h"
#include "bufferContentsRunner.h"
#include "commandRunnersAuto.h"
#include "unsupportedCommandRunner.h"
#include "usmMemoryUpdateRunner.h"

namespace gits::opencl {

namespace {

CommandRunnerBase* NewRunner(CommandId id) {
  switch (id) {
  // Written by hand, see player/include/unsupportedCommandRunner.h,
  // player/include/blockingCallReturnedRunner.h, player/include/usmMemoryUpdateRunner.h and
  // player/include/bufferContentsRunner.h.
  case CommandId::ID_META_UNSUPPORTED_COMMAND:
    return new UnsupportedCommandRunner();
  case CommandId::ID_META_BLOCKING_CALL_RETURNED:
    return new BlockingCallReturnedRunner();
  case CommandId::ID_META_USM_MEMORY_UPDATE:
    return new UsmMemoryUpdateRunner();
  case CommandId::ID_META_USM_WRITER_EVENT:
    return new UsmWriterEventRunner();
  case CommandId::ID_META_BUFFER_CONTENTS:
    return new BufferContentsRunner();
% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
  case CommandId::${command_id_name(cmd)}:
    return new ${cmd.name}Runner();
% endfor
% if guard:
#endif
% endif
% endfor
  default:
    return nullptr;
  }
}

} // namespace

stream::CommandRunner* OpenCLCommandFactory::CreateCommand(unsigned id) {
  CommandRunnerBase* runner = NewRunner(static_cast<CommandId>(id));
  if (runner != nullptr) {
    runner->SetCommandId(static_cast<CommandId>(id));
  }
  return runner;
}

} // namespace gits::opencl
