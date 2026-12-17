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

namespace gits {
namespace vulkan {

StatisticsService::StatisticsService(const StatisticsConfig& cfg,
                                     gits::MessageBus& msgBus,
                                     std::vector<std::string> commandNames)
    : m_Cfg(cfg),
      m_MsgBus(msgBus),
      m_Writer("Vulkan", msgBus),
      m_CommandNames(std::move(commandNames)),
      m_CallNums(std::make_unique<std::atomic<unsigned>[]>(m_CommandNames.size())),
      m_FrameInfos(m_CommandNames.size()) {
  if (cfg.IsCapture) {
    const TopicId resultsTopic = cfg.IsRecording ? TOPIC_STREAM_SAVED : TOPIC_PROGRAM_EXIT;
    m_SubscriptionId = m_MsgBus.subscribe({PUBLISHER_RECORDER, resultsTopic},
                                          [this](Topic t, const MessagePtr& m) { WriteResults(); });
  } else {
    m_SubscriptionId = m_MsgBus.subscribe({PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT},
                                          [this](Topic t, const MessagePtr& m) { WriteResults(); });
    m_FrameEndSubscriptionId = m_MsgBus.subscribe({PUBLISHER_PLAYER, TOPIC_FRAME_END},
                                                  [this](Topic, const MessagePtr&) { FrameEnd(); });
  }
}

StatisticsService::~StatisticsService() {
  m_MsgBus.unsubscribe(m_SubscriptionId);
  if (m_FrameEndSubscriptionId) {
    m_MsgBus.unsubscribe(*m_FrameEndSubscriptionId);
  }
}

void StatisticsService::Present() {
  if (m_Cfg.IsCapture) {
    FrameEnd();
  }
}

void StatisticsService::StateRestoreBegin() {
  std::lock_guard lock(m_Mutex);
  m_StateRestore = true;
}

void StatisticsService::StateRestoreEnd() {
  std::lock_guard lock(m_Mutex);
  m_StateInitCallsNum = CallsNum();
  m_StateRestore = false;
}

unsigned StatisticsService::CallsNum() const {
  unsigned callsNum = 0;
  for (size_t i = 0; i < m_CommandNames.size(); ++i) {
    callsNum += m_CallNums[i].load(std::memory_order_relaxed);
  }
  return callsNum;
}

void StatisticsService::FrameEnd() {
  std::lock_guard lock(m_Mutex);
  if (m_StateRestore) {
    return;
  }
  ++m_FramesNum;
  for (size_t i = 0; i < m_CommandNames.size(); ++i) {
    // Commands not called yet have no statistics.
    const unsigned num = m_CallNums[i].load(std::memory_order_relaxed);
    if (num == 0) {
      continue;
    }
    FrameInfo& info = m_FrameInfos[i];
    const unsigned frameNum = num - info.PreviousNum;
    if (frameNum > 0) {
      ++info.FrameNum;
    }
    info.MinFrameNum = std::min(info.MinFrameNum, frameNum);
    info.MaxFrameNum = std::max(info.MaxFrameNum, frameNum);
    info.PreviousNum = num;
  }
}

void StatisticsService::WriteResults() {
  std::lock_guard lock(m_Mutex);
  std::vector<unsigned> nums(m_CommandNames.size());
  unsigned callsNum = 0;
  std::vector<size_t> called;
  for (size_t i = 0; i < m_CommandNames.size(); ++i) {
    nums[i] = m_CallNums[i].load(std::memory_order_relaxed);
    callsNum += nums[i];
    if (nums[i] > 0) {
      called.push_back(i);
    }
  }
  std::ranges::sort(called,
                    [this](size_t a, size_t b) { return m_CommandNames[a] < m_CommandNames[b]; });

  YAML::Node apiCalls;
  for (size_t i : called) {
    const FrameInfo& info = m_FrameInfos[i];
    YAML::Node call;
    call["Name"] = m_CommandNames[i];
    call["Num"] = nums[i];
    call["FrNum"] = info.FrameNum;
    call["MinPFr"] = info.MinFrameNum;
    call["MaxPFr"] = info.MaxFrameNum;
    apiCalls.push_back(call);
  }

  StatisticsSummary summary;
  summary.ApiFunctionsNum = static_cast<unsigned>(called.size());
  summary.FramesNum = m_FramesNum;
  summary.CallsNum = callsNum;
  summary.StateInitCallsNum = m_StateInitCallsNum;
  // The recorder creates the dump directory only when it records a stream.
  const std::filesystem::path path(m_Cfg.Output);
  if (path.has_parent_path()) {
    std::error_code error;
    std::filesystem::create_directories(path.parent_path(), error);
    if (error) {
      LOG_WARNING << "StatisticsService - failed to create directory "
                  << path.parent_path().string() << ": " << error.message();
    }
  }
  m_Writer.Write(m_Cfg.Output, summary, apiCalls);
}

} // namespace vulkan
} // namespace gits
