// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "messageBus.h"
#include "statisticsWriter.h"

#include <functional>
#include <limits>
#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace gits::opengl {

struct StatisticsConfig {
  std::string Output;
};

// Counts replayed calls per command and per frame of the stream, and writes them on program exit.
// In a stream with two APIs, the frames are ended by the API that presents. The player replays
// every command on one thread, so the counts need no synchronization.
class StatisticsService {
public:
  // Counts the calls of each command by its index in `commandNames`.
  StatisticsService(StatisticsConfig cfg,
                    gits::MessageBus& msgBus,
                    std::vector<std::string> commandNames);
  ~StatisticsService();
  StatisticsService(const StatisticsService&) = delete;
  StatisticsService& operator=(const StatisticsService&) = delete;

  // Commands whose key has STATE_RESTORE_KEY_MASK set are counted as state initialization.
  void Command(unsigned index, GITSKey key) {
    ++m_CallNums[index];
    if (key & STATE_RESTORE_KEY_MASK) {
      ++m_StateInitCallsNum;
    }
  }
  // Counts a command by the name the stream carries for it, which may be missing from
  // `commandNames`.
  void Command(std::string_view name, GITSKey key);

private:
  void FrameEnd();
  void WriteResults();

  struct FrameInfo {
    unsigned FrameNum{};
    unsigned MinFrameNum{std::numeric_limits<unsigned>::max()};
    unsigned MaxFrameNum{};
    // The calls before the current frame.
    unsigned PreviousNum{};
  };

  const StatisticsConfig m_Cfg;
  gits::MessageBus& m_MsgBus;
  StatisticsWriter m_Writer;
  unsigned m_SubscriptionId{};
  unsigned m_FrameEndSubscriptionId{};
  unsigned m_FramesNum{};
  unsigned m_StateInitCallsNum{};
  std::vector<std::string> m_CommandNames;
  std::vector<unsigned> m_CallNums;
  std::vector<FrameInfo> m_FrameInfos;
  // The index of each name, built by the first command counted by name.
  std::map<std::string, unsigned, std::less<>> m_Indices;
};

} // namespace gits::opengl
