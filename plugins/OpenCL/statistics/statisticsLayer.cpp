// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "statisticsLayer.h"

#include "yaml-cpp/yaml.h"

#include <filesystem>

namespace gits::opencl {

StatisticsLayer::StatisticsLayer(const StatisticsConfig& cfg, gits::MessageBus& msgBus)
    : Layer("StatisticsPlugin"), m_Cfg(cfg), m_MsgBus(msgBus), m_Writer("OpenCL", msgBus) {
  const auto write = [this](Topic, const MessagePtr&) { WriteResults(); };
  if (cfg.IsCapture && !cfg.IsRecording) {
    // No stream is saved, so the results are written when the recorder closes.
    m_SubscriptionIds.push_back(
        m_MsgBus.subscribe({PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER}, write));
    m_SubscriptionIds.push_back(
        m_MsgBus.subscribe({PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT}, write));
  } else if (cfg.IsCapture) {
    // The recorder drops the commands made while it closes, before it saves the stream. It
    // closes when a plugin asks it to and at program exit.
    const auto stop = [this](Topic, const MessagePtr&) {
      std::lock_guard<std::mutex> lock(m_Mutex);
      m_Stopped = true;
    };
    m_SubscriptionIds.push_back(m_MsgBus.subscribe({PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER}, stop));
    m_SubscriptionIds.push_back(m_MsgBus.subscribe({PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT}, stop));
    m_SubscriptionIds.push_back(
        m_MsgBus.subscribe({PUBLISHER_RECORDER, TOPIC_STREAM_SAVED}, write));
  } else {
    m_SubscriptionIds.push_back(m_MsgBus.subscribe({PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT}, write));
  }
}

StatisticsLayer::~StatisticsLayer() {
  for (const unsigned id : m_SubscriptionIds) {
    m_MsgBus.unsubscribe(id);
  }
}

void StatisticsLayer::Post(Command& command) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  if (m_Stopped) {
    return;
  }
  ++m_CallsNum;
  ++m_Calls[command.GetName()];
}

void StatisticsLayer::WriteResults() {
  YAML::Node apiCalls;
  StatisticsSummary summary;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_Stopped = true;
    if (m_ResultsWritten) {
      return;
    }
    m_ResultsWritten = true;
    for (const auto& [name, num] : m_Calls) {
      YAML::Node call;
      call["Name"] = name;
      call["Num"] = num;
      apiCalls.push_back(call);
    }
    summary.ApiFunctionsNum = static_cast<unsigned>(m_Calls.size());
    summary.CallsNum = m_CallsNum;
  }
  if (m_Cfg.IsCapture) {
    // The dump directory exists only when a stream is recorded.
    std::filesystem::create_directories(std::filesystem::path(m_Cfg.Output).parent_path());
  }
  m_Writer.Write(m_Cfg.Output, summary, apiCalls);
}

} // namespace gits::opencl
