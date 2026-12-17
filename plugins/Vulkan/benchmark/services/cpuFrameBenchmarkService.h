// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "../config.h"
#include "benchmarkWriter.h"
#include "messageBus.h"

#include <chrono>
#include <optional>
#include <vector>

namespace gits {
namespace vulkan {

// Measures per-frame (present-to-present) CPU frame times and writes them to a
// .csv file. The average FPS is computed over a steady-state window that
// excludes the first WarmupFrames presents. Results are flushed when the stream
// is saved (capture), when the recorder exits without recording a stream, or
// when the player exits (playback), via the MessageBus.
// The recorder counts presents; the player counts the frame ends of the stream,
// which in a stream with several APIs the API that presents records, so that
// the benchmark plugins of all of them write the same frames (BenchmarkWriter).
class CpuFrameBenchmarkService {
public:
  CpuFrameBenchmarkService(const BenchmarkConfig& cfg, gits::MessageBus& msgBus);
  ~CpuFrameBenchmarkService();
  CpuFrameBenchmarkService(const CpuFrameBenchmarkService&) = delete;
  CpuFrameBenchmarkService& operator=(const CpuFrameBenchmarkService&) = delete;

  void OnStart();
  void OnPostPresent();

private:
  void OnFrameEnd();
  void WriteResults();

private:
  const BenchmarkConfig m_Cfg;
  gits::MessageBus& m_MsgBus;
  BenchmarkWriter m_Writer;
  // Start baseline, captured once at the first vkCreateInstance if no frame was
  // counted before it. Used ONLY to
  // give CSV frame 1 an instance-creation -> first-present duration; it never
  // enters the FPS window (which is anchored at a present).
  bool m_Start{true};
  std::chrono::steady_clock::time_point m_StartTime{};
  // One steady_clock timestamp per counted present or frame end. The per-frame
  // time of frame i (i >= 2) is m_PresentTimes[i] - m_PresentTimes[i - 1].
  std::vector<std::chrono::steady_clock::time_point> m_PresentTimes;
  unsigned m_SubscriptionId{};
  std::optional<unsigned> m_FrameEndSubscriptionId;
};

} // namespace vulkan
} // namespace gits
