// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "statisticsService.h"

#include "log.h"

#include "yaml-cpp/yaml.h"

#include <algorithm>
#include <filesystem>
#include <system_error>
#include <utility>

namespace gits::opengl {

StatisticsService::StatisticsService(StatisticsConfig cfg,
                                     gits::MessageBus& msgBus,
                                     std::vector<std::string> commandNames)
    : m_Cfg(std::move(cfg)),
      m_MsgBus(msgBus),
      m_Writer("OpenGL", msgBus),
      m_IndexedCommandsNum(commandNames.size()),
      m_CallNums(std::make_unique<std::atomic<unsigned>[]>(m_IndexedCommandsNum)),
      m_CommandNames(std::move(commandNames)),
      m_FrameInfos(m_CommandNames.size()) {
  const auto write = [this](Topic, const MessagePtr&) { WriteResults(); };
  if (!m_Cfg.IsCapture) {
    m_SubscriptionIds.push_back(m_MsgBus.subscribe({PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT}, write));
    m_SubscriptionIds.push_back(m_MsgBus.subscribe(
        {PUBLISHER_PLAYER, TOPIC_FRAME_END}, [this](Topic, const MessagePtr&) { FrameEnd(); }));
  } else if (m_Cfg.IsRecording) {
    // Saved after the last command is written.
    m_SubscriptionIds.push_back(
        m_MsgBus.subscribe({PUBLISHER_RECORDER, TOPIC_STREAM_SAVED}, write));
  } else {
    // No stream is saved, so the results are written when the recorder closes.
    m_SubscriptionIds.push_back(
        m_MsgBus.subscribe({PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER}, write));
    m_SubscriptionIds.push_back(
        m_MsgBus.subscribe({PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT}, write));
  }
}

StatisticsService::~StatisticsService() {
  for (const unsigned id : m_SubscriptionIds) {
    m_MsgBus.unsubscribe(id);
  }
}

void StatisticsService::Count(std::string_view name, GITSKey key) {
  unsigned index;
  {
    const std::lock_guard<std::mutex> lock(m_Mutex);
    if (m_Indices.empty()) {
      for (unsigned i = 0; i < m_IndexedCommandsNum; ++i) {
        m_Indices.emplace(m_CommandNames[i], i);
      }
    }
    auto it = m_Indices.find(name);
    if (it == m_Indices.end()) {
      it = m_Indices.emplace(std::string(name), static_cast<unsigned>(m_CommandNames.size())).first;
      m_CommandNames.emplace_back(name);
      m_FrameInfos.emplace_back();
      m_NamedCallNums.push_back(0);
    }
    index = it->second;
    if (index >= m_IndexedCommandsNum) {
      ++m_NamedCallNums[index - m_IndexedCommandsNum];
      CountStateInit(key);
      return;
    }
  }
  Count(index, key);
}

unsigned StatisticsService::LoadCallNum(size_t index) const {
  return index < m_IndexedCommandsNum ? m_CallNums[index].load(std::memory_order_relaxed)
                                      : m_NamedCallNums[index - m_IndexedCommandsNum];
}

void StatisticsService::FrameEnd() {
  const std::lock_guard<std::mutex> lock(m_Mutex);
  for (size_t i = 0; i < m_CommandNames.size(); ++i) {
    // Commands not called yet have no statistics.
    const unsigned num = LoadCallNum(i);
    if (num == 0) {
      continue;
    }
    FrameInfo& info = m_FrameInfos[i];
    // A command first called after some frames was called zero times in each of them.
    if (info.PreviousNum == 0 && m_FramesNum > 0) {
      info.MinFrameNum = 0;
    }
    const unsigned frameNum = num - info.PreviousNum;
    if (frameNum > 0) {
      ++info.FrameNum;
    }
    info.MinFrameNum = std::min(info.MinFrameNum, frameNum);
    info.MaxFrameNum = std::max(info.MaxFrameNum, frameNum);
    info.PreviousNum = num;
  }
  ++m_FramesNum;
}

void StatisticsService::WriteResults() {
  const std::lock_guard<std::mutex> lock(m_Mutex);
  if (m_Cfg.IsCapture) {
    if (m_ResultsWritten) {
      return;
    }
    m_ResultsWritten = true;
  }
  std::vector<unsigned> nums(m_CommandNames.size());
  std::vector<unsigned> called;
  unsigned callsNum = 0;
  for (unsigned i = 0; i < nums.size(); ++i) {
    nums[i] = LoadCallNum(i);
    if (nums[i] > 0) {
      called.push_back(i);
      callsNum += nums[i];
    }
  }
  std::ranges::sort(
      called, [this](unsigned a, unsigned b) { return m_CommandNames[a] < m_CommandNames[b]; });

  YAML::Node apiCalls;
  for (unsigned i : called) {
    const FrameInfo& info = m_FrameInfos[i];
    YAML::Node call;
    call["Name"] = m_CommandNames[i];
    call["Num"] = nums[i];
    call["FrNum"] = info.FrameNum;
    // A command first called after the last frame end was called zero times in each frame, and
    // without frame ends there are no calls per frame.
    call["MinPFr"] = info.PreviousNum == 0 ? 0u : info.MinFrameNum;
    call["MaxPFr"] = info.MaxFrameNum;
    apiCalls.push_back(call);
  }

  StatisticsSummary summary;
  summary.ApiFunctionsNum = static_cast<unsigned>(called.size());
  summary.FramesNum = m_FramesNum;
  summary.CallsNum = callsNum;
  summary.StateInitCallsNum = m_StateInitCallsNum.load(std::memory_order_relaxed);
  const std::filesystem::path path(m_Cfg.Output);
  if (m_Cfg.IsCapture && path.has_parent_path()) {
    // The recorder creates the dump directory only when it records a stream.
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) {
      LOG_WARNING << "Statistics - failed to create directory " << path.parent_path().string()
                  << ": " << error.message();
    }
  }
  m_Writer.Write(m_Cfg.Output, summary, apiCalls);
}

} // namespace gits::opengl
