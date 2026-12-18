// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "statisticsLayer.h"

#include "yaml-cpp/yaml.h"

#include <cstddef>
#include <filesystem>
#include <utility>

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
    const auto stop = [this](Topic, const MessagePtr&) { Stop(); };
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
  Count(command);
}

bool StatisticsLayer::Count(const Command& command) {
  const std::size_t index = CommandIndex(command.GetId());
  if (index < COMMAND_INDEX_COUNT) {
    // Stop takes the count with a read-modify-write of the same counter, so the order of the
    // operations on the counter alone decides whether an increment is in the count.
    return (m_Calls[index].fetch_add(1, std::memory_order_relaxed) & STOPPED) == 0;
  }
  std::lock_guard<std::mutex> lock(m_Mutex);
  if (m_Stopped) {
    return false;
  }
  ++m_CallsByName[command.GetName()];
  return true;
}

void StatisticsLayer::Stop() {
  std::lock_guard<std::mutex> lock(m_Mutex);
  if (m_Stopped) {
    return;
  }
  m_Stopped = true;
  for (std::size_t index = 0; index < COMMAND_INDEX_COUNT; ++index) {
    m_CallsAtStop[index] = m_Calls[index].fetch_or(STOPPED, std::memory_order_relaxed);
  }
}

void StatisticsLayer::WriteResults() {
  Stop();
  std::map<std::string, unsigned> calls;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (m_ResultsWritten) {
      return;
    }
    m_ResultsWritten = true;
    calls = std::move(m_CallsByName);
    for (std::size_t index = 0; index < COMMAND_INDEX_COUNT; ++index) {
      if (const uint64_t num = m_CallsAtStop[index]; num != 0) {
        calls[COMMAND_NAMES[index]] += static_cast<unsigned>(num);
      }
    }
  }
  YAML::Node apiCalls;
  StatisticsSummary summary;
  for (const auto& [name, num] : calls) {
    YAML::Node call;
    call["Name"] = name;
    call["Num"] = num;
    apiCalls.push_back(call);
    summary.CallsNum += num;
  }
  summary.ApiFunctionsNum = static_cast<unsigned>(calls.size());
  if (m_Cfg.IsCapture) {
    // The dump directory exists only when a stream is recorded.
    std::filesystem::create_directories(std::filesystem::path(m_Cfg.Output).parent_path());
  }
  m_Writer.Write(m_Cfg.Output, summary, apiCalls);
}

} // namespace gits::opencl
