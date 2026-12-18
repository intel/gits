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
#include <utility>

namespace gits::opengl {

StatisticsService::StatisticsService(StatisticsConfig cfg,
                                     gits::MessageBus& msgBus,
                                     std::vector<std::string> commandNames)
    : m_Cfg(std::move(cfg)),
      m_MsgBus(msgBus),
      m_Writer("OpenGL", msgBus),
      m_CommandNames(std::move(commandNames)),
      m_CallNums(m_CommandNames.size()),
      m_FrameInfos(m_CommandNames.size()) {
  m_SubscriptionId = m_MsgBus.subscribe({PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT},
                                        [this](Topic, const MessagePtr&) { WriteResults(); });
  m_FrameEndSubscriptionId = m_MsgBus.subscribe({PUBLISHER_PLAYER, TOPIC_FRAME_END},
                                                [this](Topic, const MessagePtr&) { FrameEnd(); });
}

StatisticsService::~StatisticsService() {
  m_MsgBus.unsubscribe(m_SubscriptionId);
  m_MsgBus.unsubscribe(m_FrameEndSubscriptionId);
}

void StatisticsService::Command(std::string_view name, GITSKey key) {
  if (m_Indices.empty()) {
    for (unsigned i = 0; i < m_CommandNames.size(); ++i) {
      m_Indices.emplace(m_CommandNames[i], i);
    }
  }
  auto it = m_Indices.find(name);
  if (it == m_Indices.end()) {
    it = m_Indices.emplace(std::string(name), static_cast<unsigned>(m_CommandNames.size())).first;
    m_CommandNames.emplace_back(name);
    m_CallNums.push_back(0);
    m_FrameInfos.emplace_back();
  }
  Command(it->second, key);
}

void StatisticsService::FrameEnd() {
  for (size_t i = 0; i < m_CallNums.size(); ++i) {
    // Commands not called yet have no statistics.
    const unsigned num = m_CallNums[i];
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
  std::vector<unsigned> called;
  unsigned callsNum = 0;
  for (unsigned i = 0; i < m_CallNums.size(); ++i) {
    if (m_CallNums[i] > 0) {
      called.push_back(i);
      callsNum += m_CallNums[i];
    }
  }
  std::ranges::sort(
      called, [this](unsigned a, unsigned b) { return m_CommandNames[a] < m_CommandNames[b]; });

  YAML::Node apiCalls;
  for (unsigned i : called) {
    const FrameInfo& info = m_FrameInfos[i];
    YAML::Node call;
    call["Name"] = m_CommandNames[i];
    call["Num"] = m_CallNums[i];
    call["FrNum"] = info.FrameNum;
    // A command first called after the last frame end was called zero times in each frame.
    call["MinPFr"] = info.PreviousNum == 0 && m_FramesNum > 0 ? 0u : info.MinFrameNum;
    call["MaxPFr"] = info.MaxFrameNum;
    apiCalls.push_back(call);
  }

  StatisticsSummary summary;
  summary.ApiFunctionsNum = static_cast<unsigned>(called.size());
  summary.FramesNum = m_FramesNum;
  summary.CallsNum = callsNum;
  summary.StateInitCallsNum = m_StateInitCallsNum;
  m_Writer.Write(m_Cfg.Output, summary, apiCalls);
}

} // namespace gits::opengl
