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
#include "subcaptureSession.h"

#include <cstdint>
#include <filesystem>
#include <functional>
#include <optional>
#include <string>
#include <unordered_set>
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
//
// In a stream shared with another API, the range is one of the frames that API ends, or a range
// of launches, and the layer takes part in the subcapture of all APIs
// (stream::SubcaptureSession): it restores the state of OpenCL after the APIs whose objects
// OpenCL shares, and requires those objects of them. All APIs run their analysis pass together,
// whatever Optimize is. For a range of launches, the layer ends the frames of the session: the
// state of all APIs is restored at the first command of the range, and the subcapture of all
// ends after its last launch.
class SubcaptureLayer : public Layer, public stream::SubcaptureSession::Participant {
public:
  // The blocking calls that did not return yet, by thread and key.
  using PendingCalls = std::function<std::vector<std::pair<uint32_t, uint64_t>>()>;

  // `launches` is the text of the option `range` comes from, of a stream with OpenCL only or
  // shared with another API. Throws std::runtime_error for an analysis file that a recording
  // pass cannot use.
  SubcaptureLayer(LaunchRange range, const std::string& launches, PendingCalls pendingCalls);
  // The subcapture of the frames `range` of a stream shared with another API; `frames` is the
  // text of the option. Throws as the other.
  SubcaptureLayer(FrameRange range, const std::string& frames, PendingCalls pendingCalls);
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

  void PrepareRestoreState() override;
  void RestoreState() override;
  void EndFrame() override;

private:
  // Whether the range starts after the start of the stream, so that the state it starts with is
  // restored.
  bool StartsLater() const {
    return m_Frames ? m_Frames->First > 1 : m_Range.First > 1;
  }
  bool RestoresContents(GITSKey key) const {
    return !m_Optimized || m_Analysis.Used.contains(key);
  }
  // Whether the range is one of frames, which another API of the stream ends, rather than one
  // of launches.
  bool IsFrameRange() const {
    return m_Frames && !m_SharedLaunches;
  }
  // The range in the analysis file and the subcapture path: launches-<range> or frames-<range>.
  std::string RangeName() const;
  // Takes part in the subcapture of all APIs of a shared stream, for the frames m_Frames.
  void JoinSession();
  void UseAnalysis(const std::string& fileName);
  void OpenSession();
  // Opens the subcapture and restores the state the range starts with, with commands of the
  // thread `threadId`, if it starts after the first launch; in the analysis pass checks only
  // that it can be restored.
  void Start(uint32_t threadId);
  // Writes what completes the work of the range, on the thread `threadId`, or the analysis.
  void End(uint32_t threadId);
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
  // contents the state restore did not restore, or enqueues a kernel of a program with
  // variables in the global address space that a kernel ran of before the range; in the
  // analysis pass adds the objects created before the range it uses to m_Analysis.
  void CheckUses(const Command& command);
  // In a stream shared with another API: requires the objects of OpenGL that `command` makes
  // memory objects of, and tells the session of the payloads of semaphores that OpenCL imported
  // from another API. The analysis pass adds the objects of OpenGL the range makes memory objects
  // of to m_Analysis; an optimized recording pass throws, after Discard, for one the analysis
  // did not require.
  void TrackShared(const Command& command);

  LaunchRange m_Range;
  std::string m_Launches;
  // With frames, m_Range and m_Launches are not used, unless m_SharedLaunches.
  std::optional<FrameRange> m_Frames;
  std::string m_FramesText;
  // A range of launches of a stream shared with another API: m_Frames is the frame of the
  // session that the range is.
  bool m_SharedLaunches{};
  // The frame the other API of the stream is in, from 1.
  uint32_t m_CurrentFrame{1};
  // The thread of the OpenCL command the stream reached last.
  uint32_t m_ThreadId{};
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
  // The programs CheckUses found without variables in the global address space.
  std::unordered_set<GITSKey> m_ProgramsWithoutVariables;
};

} // namespace gits::opencl
