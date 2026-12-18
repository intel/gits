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

#include <atomic>
#include <functional>
#include <limits>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <string_view>
#include <vector>

namespace gits::opengl {

struct StatisticsConfig {
  std::string Output;
  bool IsCapture{};
  // Whether the recorder writes a stream (Common.Recorder.Enabled).
  bool IsRecording{};
};

// Counts the calls per command and per frame, and writes them when the player exits, when the
// recorder saved the stream, or, when it writes none, when the recorder closes. The player counts
// the commands of the stream, with the frames that any API of the stream ends. While recording, the
// recorder counts the same: the commands written to the stream, on the stream writing thread.
// Otherwise it counts the commands its layers are given on every thread of the application, with
// the frames ended by the swaps after which it would record a frame end.
class StatisticsService {
public:
  // Counts the calls of each command by its index in `commandNames`.
  StatisticsService(StatisticsConfig cfg,
                    gits::MessageBus& msgBus,
                    std::vector<std::string> commandNames);
  ~StatisticsService();
  StatisticsService(const StatisticsService&) = delete;
  StatisticsService& operator=(const StatisticsService&) = delete;

  bool CountsWrittenCommands() const {
    return m_Cfg.IsRecording;
  }

  // A command a layer is given. Commands whose key has STATE_RESTORE_KEY_MASK set are counted as
  // state initialization.
  void Command(unsigned index, GITSKey key) {
    if (!m_Cfg.IsRecording) {
      Count(index, key);
    }
  }
  // A command by the name the stream carries for it, which may be missing from `commandNames`.
  void Command(std::string_view name, GITSKey key) {
    if (!m_Cfg.IsRecording) {
      Count(name, key);
    }
  }
  // A swap after which the recorder records a frame end.
  void SwapBuffers() {
    if (m_Cfg.IsCapture && !m_Cfg.IsRecording) {
      FrameEnd();
    }
  }

  // A command written to the stream while recording. The recorder records no state initialization.
  void WrittenCommand(unsigned index) {
    Count(index, 0);
  }
  void WrittenCommand(std::string_view name) {
    Count(name, 0);
  }
  void WrittenFrameEnd() {
    FrameEnd();
  }

private:
  // Any thread may count. The counters of `commandNames` never move, so they are counted without
  // the mutex; those of names missing from it are counted under it.
  void Count(unsigned index, GITSKey key) {
    m_CallNums[index].fetch_add(1, std::memory_order_relaxed);
    CountStateInit(key);
  }
  void Count(std::string_view name, GITSKey key);
  void CountStateInit(GITSKey key) {
    if (key & STATE_RESTORE_KEY_MASK) {
      m_StateInitCallsNum.fetch_add(1, std::memory_order_relaxed);
    }
  }
  void FrameEnd();
  void WriteResults();
  unsigned LoadCallNum(size_t index) const;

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
  std::vector<unsigned> m_SubscriptionIds;
  // The commands of `commandNames`, whose calls m_CallNums counts.
  const size_t m_IndexedCommandsNum;
  const std::unique_ptr<std::atomic<unsigned>[]> m_CallNums;
  std::atomic<unsigned> m_StateInitCallsNum{};
  // Guards the members below.
  std::mutex m_Mutex;
  bool m_ResultsWritten{};
  unsigned m_FramesNum{};
  // The calls of each name missing from `commandNames`, by index minus m_IndexedCommandsNum.
  std::vector<unsigned> m_NamedCallNums;
  std::vector<std::string> m_CommandNames;
  std::vector<FrameInfo> m_FrameInfos;
  // The index of each name, built by the first command counted by name.
  std::map<std::string, unsigned, std::less<>> m_Indices;
};

} // namespace gits::opengl
