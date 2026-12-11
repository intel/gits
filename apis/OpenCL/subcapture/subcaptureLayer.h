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
#include "subcaptureAnalysis.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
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
//
// With Common.Player.Subcapture.Optimize, a range that starts after the first launch takes two
// passes: the analysis pass writes the objects the range uses (subcaptureAnalysis.h) and no
// subcapture, the recording pass restores the contents of only those. Without it, or for a
// range from the first launch, which has no state restore, one pass records the subcapture.
// Either pass stops at the start of the range for state it cannot restore.
class SubcaptureLayer : public Layer {
public:
  // The blocking calls that did not return yet, by thread and key.
  using PendingCalls = std::function<std::vector<std::pair<uint32_t, uint64_t>>()>;

  // `launches` is the text of the option `range` comes from. Throws std::runtime_error for an
  // analysis file that a recording pass cannot use.
  SubcaptureLayer(LaunchRange range, const std::string& launches, PendingCalls pendingCalls);
  ~SubcaptureLayer() override;

  // The command `id` that the stream holds as the `size` bytes `data` is about to run.
  void StreamCommand(CommandId id, const char* data, uint64_t size);

  void Pre(Command& command) override;
  void Post(Command& command) override;

  // The player exits. Logs an error and removes the subcapture if the stream ended before
  // the range did.
  void Finish();

  bool IsAnalysisPass() const {
    return m_AnalysisPass;
  }

private:
  // Opens the subcapture and restores the state the range starts with, with commands of the
  // thread `threadId`, if it starts after the first launch; in the analysis pass checks only
  // that it can be restored.
  void Start(uint32_t threadId);
  void End(const Command& launch);
  void Close();
  // Closes the subcapture and removes the stream written so far.
  void Discard();
  // Calls `call`, and rethrows what it throws after Discard.
  template <typename CallT>
  void DiscardOnThrow(CallT&& call) {
    try {
      call();
    } catch (...) {
      Discard();
      throw;
    }
  }
  // Throws, after Discard, if `command` of the range uses an object created before it whose
  // contents the state restore did not restore; in the analysis pass adds the objects created
  // before the range it uses to m_Analysis.
  void CheckUses(const Command& command);

  LaunchRange m_Range;
  std::string m_Launches;
  PendingCalls m_PendingCalls;
  LaunchCounter m_LaunchCounter;
  StateTracker m_Tracker;
  bool m_AnalysisPass{};
  std::string m_AnalysisFile;
  // What the analysis pass found; in the recording pass, whether it restores the contents of
  // only the objects the analysis found.
  SubcaptureAnalysis m_Analysis;
  bool m_Optimized{};
  enum class Stage {
    Before,
    InRange,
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
