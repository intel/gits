// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "launchNumbering.h"
#include "launchRange.h"
#include "layerAuto.h"
#include "stateTracker.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <utility>
#include <vector>

namespace gits::opencl {

// Writes the subcapture of a range of kernel launches of a stream with OpenCL only to a new
// stream (Common.Player.SubcapturePath): the state the range starts with, the commands of the
// stream from the first launch of the range to the last, as the stream holds them, and then
// what completes the work of the range.
//
// The commands of the range are those the stream holds between the two launches. The player
// gives a blocking call to the driver after the commands that follow it (see
// blockingCallService.h), so the layer takes the commands as the stream holds them from the
// runners (StreamCommand), and their state from the layers' calls.
class SubcaptureLayer : public Layer {
public:
  // The blocking calls that did not return yet, by thread and key.
  using PendingCalls = std::function<std::vector<std::pair<uint32_t, uint64_t>>()>;

  SubcaptureLayer(LaunchRange range, PendingCalls pendingCalls);
  ~SubcaptureLayer() override;

  // The command `id` that the stream holds as the `size` bytes `data` is about to run.
  void StreamCommand(CommandId id, const char* data, uint64_t size);

  void Pre(Command& command) override;
  void Post(Command& command) override;

  // The player exits. Logs an error and removes the subcapture if the stream ended before
  // the range did.
  void Finish();

private:
  void Start();
  void End(const Command& launch);
  void Close();

  LaunchRange m_Range;
  PendingCalls m_PendingCalls;
  LaunchCounter m_Launches;
  StateTracker m_Tracker;
  enum class Stage {
    Before,
    Recording,
    Done,
  };
  Stage m_Stage{Stage::Before};
  // The command StreamCommand was given last, which Pre gets next unless it was deferred.
  const char* m_Data{};
  uint64_t m_DataSize{};
  GITSKey m_DataKey{};
  // The key of the last launch of the range, once the stream reached it.
  GITSKey m_LastLaunchKey{};
};

} // namespace gits::opencl
