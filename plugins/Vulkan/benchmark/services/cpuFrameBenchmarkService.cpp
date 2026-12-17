// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "cpuFrameBenchmarkService.h"
#include "log.h"

#include <sstream>

namespace gits {
namespace vulkan {

CpuFrameBenchmarkService::CpuFrameBenchmarkService(const BenchmarkConfig& cfg,
                                                   gits::MessageBus& msgBus)
    : m_Cfg(cfg),
      m_MsgBus(msgBus),
      m_Writer("Vulkan", BenchmarkWriter::Table::Frames, cfg.Output, msgBus) {
  if (cfg.IsCapture) {
    const TopicId resultsTopic = cfg.IsRecording ? TOPIC_STREAM_SAVED : TOPIC_PROGRAM_EXIT;
    m_SubscriptionId = m_MsgBus.subscribe({PUBLISHER_RECORDER, resultsTopic},
                                          [this](Topic t, const MessagePtr& m) { WriteResults(); });
  } else {
    m_SubscriptionId = m_MsgBus.subscribe({PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT},
                                          [this](Topic t, const MessagePtr& m) { WriteResults(); });
    m_FrameEndSubscriptionId =
        m_MsgBus.subscribe({PUBLISHER_PLAYER, TOPIC_FRAME_END},
                           [this](Topic t, const MessagePtr& m) { OnFrameEnd(); });
  }
}

CpuFrameBenchmarkService::~CpuFrameBenchmarkService() {
  m_MsgBus.unsubscribe(m_SubscriptionId);
  if (m_FrameEndSubscriptionId) {
    m_MsgBus.unsubscribe(*m_FrameEndSubscriptionId);
  }
}

void CpuFrameBenchmarkService::OnStart() {
  // In a stream with several APIs the player may count frames that another API ends before the
  // first instance is created; frame 1 then has no baseline.
  if (!m_Start || !m_PresentTimes.empty()) {
    return;
  }
  m_Start = false;
  m_StartTime = std::chrono::steady_clock::now();
}

void CpuFrameBenchmarkService::OnPostPresent() {
  if (m_Cfg.IsCapture) {
    m_PresentTimes.push_back(std::chrono::steady_clock::now());
  }
}

void CpuFrameBenchmarkService::OnFrameEnd() {
  m_PresentTimes.push_back(std::chrono::steady_clock::now());
}

void CpuFrameBenchmarkService::WriteResults() {
  const auto toSeconds = [](std::chrono::steady_clock::duration d) {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(d).count() * 0.000'000'001;
  };

  // CSV: one row per counted frame. Frame 1's time is the instance-creation ->
  // first-present interval (0 if no start baseline was captured); every later
  // frame's time is the present-to-present delta.
  std::ostringstream stream;
  stream << "Frame#,Time[sec]\n";
  for (size_t i = 0; i < m_PresentTimes.size(); ++i) {
    double durationSec;
    if (i == 0) {
      durationSec = m_Start ? 0.0 : toSeconds(m_PresentTimes[0] - m_StartTime);
    } else {
      durationSec = toSeconds(m_PresentTimes[i] - m_PresentTimes[i - 1]);
    }
    stream << (i + 1) << "," << durationSec << "\n";
  }
  const std::string file = m_Writer.Write(stream.str(), m_PresentTimes.size());
  const std::string written = file.empty() ? "" : ". Frame times written to " + file;

  // Average FPS over the steady-state window, excluding the first WarmupFrames
  // presents. Anchor at the WarmupFrames-th present so the measured window is
  // t_N - t_anchor, spanning exactly measuredFrames present-to-present intervals.
  const size_t totalFrames = m_PresentTimes.size();
  const size_t warmup = m_Cfg.WarmupFrames;
  if (totalFrames > warmup) {
    // WarmupFrames-th present (1-based); with no warmup, anchor at the first present.
    const size_t anchorIdx = (warmup == 0) ? 0 : warmup - 1;
    const size_t measuredFrames = totalFrames - warmup;
    const double windowSec = toSeconds(m_PresentTimes.back() - m_PresentTimes[anchorIdx]);
    if (windowSec > 0.0) {
      const double fps = static_cast<double>(measuredFrames) / windowSec;
      LOG_INFO << "Benchmark: FPS: " << fps << " (" << measuredFrames << " frames in "
               << windowSec * 1e3 << "ms, excluding " << warmup << " warmup frames)" << written;
      return;
    }
  }

  LOG_INFO << "Benchmark: FPS: N/A (stream too short: " << totalFrames << " frames, warmup "
           << warmup << ")" << written;
}

} // namespace vulkan
} // namespace gits
