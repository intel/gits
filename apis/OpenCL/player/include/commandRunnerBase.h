// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "argumentCoders.h"
#include "blockingCallService.h"
#include "commandIdsAuto.h"
#include "commandRunner.h"

#include <optional>
#include <string>

namespace gits::opencl {

// Base of the runners of the OpenCL commands. The stream reader has the commands decoded
// by threads of its own, ahead of the thread that runs them, and an exception cannot be
// reported from there. A runner therefore keeps what a decoder refused its command for
// (see argumentCoders.h) and reports it when the command is run.
class CommandRunnerBase : public stream::CommandRunner {
public:
  // The identifier of the command in the stream, which the factory gives the runner.
  void SetCommandId(CommandId id) {
    m_Id = id;
  }

protected:
  explicit CommandRunnerBase(const char* name) : m_Name(name) {}

  // Decodes the command from `data`, the bytes the stream holds of it.
  virtual void DecodeFrom(const char* data) = 0;

  // Launches the blocking call whose launch a runner before deferred (see
  // BlockingCallService::LaunchDeferred), then throws if the command was not decoded, then
  // gives the bytes of the command to the subcapture, in the order of the stream. Run() calls
  // it first.
  void CheckDecoded() const;

  // The call whose BlockingCallReturnedCommand the command is, if it is one.
  virtual std::optional<BlockingCallService::Call> ReturnedCall() const {
    return std::nullopt;
  }

  // For a command the player cannot give to a driver yet (see NOT_REPLAYED_COMMANDS in
  // codegen/generator_player.py).
  [[noreturn]] void ThrowNotReplayed() const;

private:
  void DecodeCommand() final;

  const char* m_Name;
  CommandId m_Id{};
  std::string m_DecodeError;
};

} // namespace gits::opencl
