// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "messageBus.h"
#include "statisticsWriter.h"

#include <atomic>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <vector>

namespace gits {
namespace vulkan {

struct StatisticsConfig {
  std::string Output;
  bool IsCapture{};
  // Under the recorder, whether it records a stream.
  bool IsRecording{};
};

class StatisticsService {
public:
  // Counts the calls of each command by its index in `commandNames`.
  StatisticsService(const StatisticsConfig& cfg,
                    gits::MessageBus& msgBus,
                    std::vector<std::string> commandNames);
  ~StatisticsService();
  StatisticsService(const StatisticsService&) = delete;
  StatisticsService& operator=(const StatisticsService&) = delete;

  void StateRestoreBegin();
  void StateRestoreEnd();
  // The recorder ends a frame at each present. The player ends one at each frame end of the
  // stream, which in a stream with two APIs is recorded by the API that presents.
  void Present();
  // Called by every wrapped call, from any thread.
  void Command(unsigned index) {
    m_CallNums[index].fetch_add(1, std::memory_order_relaxed);
  }

private:
  void FrameEnd();
  void WriteResults();
  unsigned CallsNum() const;

private:
  const StatisticsConfig m_Cfg;
  gits::MessageBus& m_MsgBus;
  StatisticsWriter m_Writer;
  unsigned m_SubscriptionId{};
  std::optional<unsigned> m_FrameEndSubscriptionId;
  const std::vector<std::string> m_CommandNames;
  const std::unique_ptr<std::atomic<unsigned>[]> m_CallNums;

  // Guards the members below, which change only at frame ends and state restore.
  std::mutex m_Mutex;
  unsigned m_FramesNum{0};
  unsigned m_StateInitCallsNum{};
  bool m_StateRestore{false};

  struct FrameInfo {
    unsigned FrameNum{};
    unsigned MinFrameNum{std::numeric_limits<unsigned>::max()};
    unsigned MaxFrameNum{};
    // The calls before the current frame.
    unsigned PreviousNum{};
  };
  std::vector<FrameInfo> m_FrameInfos;
};

} // namespace vulkan
} // namespace gits
