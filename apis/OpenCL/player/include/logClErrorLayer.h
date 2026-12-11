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

namespace gits::opencl {

// Reports the commands that failed in the replay with an error code other than the one they
// had when the stream was recorded, as the LogVkError and LogDxError layers of the Vulkan and
// DirectX players do: an error for each, and a summary per command when the player exits
// (LogSummary). A command that failed as it did when it was recorded is not reported.
//
// Before the driver is called, a command holds the error code of the recording, and after it
// returned the one of the replay (Command::GetErrorCode). The player runs the commands of a
// stream on one thread, one after another; the Post of a command the application called
// blocking comes where the call returned, after the Pre of the commands up to there (see
// blockingCallService.h).
class LogClErrorLayer : public Layer {
public:
  LogClErrorLayer() : Layer("LogClError") {}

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

  // The error codes of the recording of the commands between their Pre and their Post, by key.
  std::unordered_map<uint64_t, cl_int> m_Recorded;
  std::map<std::string, Failures> m_Failures;
};

} // namespace gits::opencl
