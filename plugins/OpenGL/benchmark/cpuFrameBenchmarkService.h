// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "benchmarkWriter.h"
#include "config.h"
#include "messageBus.h"

#include <chrono>
#include <mutex>
#include <vector>

namespace gits::opengl {

// Measures per-frame (swap-to-swap) CPU frame times and writes them to a .csv file. The average
// FPS is computed over a steady-state window that excludes the first WarmupFrames swaps. Results
// are flushed when the stream is saved (capture), when the recorder closes without recording a
// stream, or when the player exits (playback), via the MessageBus; under the recorder, frames stop
// being counted once it is asked to close. The
// recorder calls its layers from every application thread, so all members are guarded by
// m_Mutex. The recorder counts swaps; the player counts the frame ends of the stream, which in a
// stream with several APIs the API that presents records, so that the benchmark plugins of all of
// them write the same frames (BenchmarkWriter).
class CpuFrameBenchmarkService {
public:
  CpuFrameBenchmarkService(const BenchmarkConfig& cfg, gits::MessageBus& msgBus);
  ~CpuFrameBenchmarkService();
  CpuFrameBenchmarkService(const CpuFrameBenchmarkService&) = delete;
  CpuFrameBenchmarkService& operator=(const CpuFrameBenchmarkService&) = delete;

  void OnStart();
  // A swap the layer counts.
  void OnFrameEnd();

private:
  void CountFrame();
  void WriteResults();

private:
  const BenchmarkConfig m_Cfg;
  gits::MessageBus& m_MsgBus;
  BenchmarkWriter m_Writer;
  std::mutex m_Mutex;
  // Start baseline, captured once at the first context creation if no frame was counted before
  // it. Used only to give CSV frame 1
  // a context-creation-to-first-swap duration; it never enters the FPS window, which is anchored
  // at a swap.
  bool m_Start{true};
  std::chrono::steady_clock::time_point m_StartTime{};
  // One timestamp per counted swap or frame end. The frame time of frame i (i >= 1) is
  // m_FrameEndTimes[i] - m_FrameEndTimes[i - 1].
  std::vector<std::chrono::steady_clock::time_point> m_FrameEndTimes;
  // Set once the recorder stops recording frames.
  bool m_Stopped{};
  bool m_ResultsWritten{};
  std::vector<unsigned> m_SubscriptionIds;
};

} // namespace gits::opengl
