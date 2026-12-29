// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "stateRestorer.h"
#include "stateTracker.h"
#include "streamHeader.h"

#include <chrono>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <utility>
#include <vector>

namespace gits::levelzero {

// Kernel launches of a stream, numbered from 1.
struct LaunchRange {
  uint64_t First{};
  uint64_t Last{};

  // "N" or "N-M"; throws for another text.
  static LaunchRange Parse(const std::string& text);
};

struct SubcaptureTarget {
  std::filesystem::path Path;
  CompressionType Compression{};
};

// Writes the launches of a range of the stream to a new stream, which starts with the state the
// first of them had. Launches count as the Benchmark and Dump plugins number them: every append
// of a kernel launch, in the order of the stream, those that failed included.
class SubcaptureLayer : public Layer {
public:
  // The bytes of the command the player runs now.
  using CommandData = std::function<std::pair<const char*, uint64_t>()>;
  // The thread and key of each blocking call of the replay that did not return.
  using PendingCalls = std::function<std::vector<std::pair<uint32_t, uint64_t>>()>;
  // Waits up to a time for the driver to return from those calls; false if it did not from one.
  using WaitForCalls = std::function<bool(std::chrono::milliseconds)>;

  SubcaptureLayer(LaunchRange range,
                  SubcaptureTarget target,
                  RestoreDriver driver,
                  ReplayMemory memory,
                  CommandData commandData,
                  PendingCalls pendingCalls,
                  WaitForCalls waitForCalls);
  ~SubcaptureLayer() override;

  void Pre(Command& command) override;
  void Post(Command& command) override;

  // The stream ended: writes the end of the range if it was reached, and fails otherwise.
  // Called before the player finishes the blocking calls that did not return.
  void Finish();

private:
  enum class Stage {
    Before,
    InRange,
    Done
  };

  void Start(uint32_t threadId);
  // Throws for a launch or an execution of lists that a graph captures instead of running.
  void CheckNotCaptured(const Command& command) const;
  // Follows the resets and executions of regular command lists in the range.
  void Executed(const Command& command);
  // Whether a regular list that launches of the range were appended to is still to be executed.
  bool AwaitsExecution();
  void End(uint32_t threadId);
  // Closes and removes the stream being written.
  void Discard();

  LaunchRange m_Range;
  SubcaptureTarget m_Target;
  RestoreDriver m_Driver;
  ReplayMemory m_Memory;
  CommandData m_CommandData;
  PendingCalls m_PendingCalls;
  WaitForCalls m_WaitForCalls;
  StateTracker m_Tracker;
  Stage m_Stage{Stage::Before};
  uint64_t m_Launches{};
  // The last launch of the range was written; the range ends once the regular lists that hold
  // launches of it were executed.
  bool m_EndPending{};
  uint32_t m_EndThreadId{};
  // The command of the last Pre is a launch of the range.
  bool m_RangeLaunch{};
  // The regular lists that hold launches of the range that did not run since, each with the
  // number of the launch it got first. A clone has that of its source, as it holds the same
  // launches.
  std::map<GITSKey, uint64_t> m_Unexecuted;
  // The regular lists the state restore left empty.
  std::set<GITSKey> m_Empty;
  // The command of the last Pre, and its bytes.
  uint64_t m_Key{};
  std::pair<const char*, uint64_t> m_Data{};
};

} // namespace gits::levelzero
