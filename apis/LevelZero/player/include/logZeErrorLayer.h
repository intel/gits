// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"

#include <cstdint>
#include <map>
#include <string>
#include <unordered_map>

namespace gits::levelzero {

// Reports the commands that failed in the replay with a result other than the one they had
// when the stream was recorded, as the LogClError layer of the OpenCL player does: an error
// for each, and a summary per command when the player exits (LogSummary). A command that
// failed as it did when it was recorded is not reported, nor is ZE_RESULT_NOT_READY, which
// is no failure.
//
// Before the driver is called, a command holds the result of the recording, and after it
// returned the one of the replay (Command::GetResult). The player gives the commands to the
// layers on one thread, but the Post of a call that blocks until its work ended comes where
// the call returned in the stream (BlockingCallService), after the Pre of other commands.
class LogZeErrorLayer : public Layer {
public:
  LogZeErrorLayer() : Layer("LogZeError") {}

  void Pre(Command& command) override;
  void Post(Command& command) override;

  // Logs how many commands of each name failed only in the replay, if any did.
  void LogSummary() const;
  // The number of commands that failed only in the replay.
  uint64_t FailureCount() const;

private:
  struct Failures {
    uint64_t Count{};
    uint64_t FirstKey{};
  };

  // The result of the recording of each command between its Pre and its Post, by its key.
  std::unordered_map<uint64_t, ze_result_t> m_Recorded;
  std::map<std::string, Failures> m_Failures;
};

} // namespace gits::levelzero
