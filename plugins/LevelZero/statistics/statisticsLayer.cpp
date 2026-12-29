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

namespace gits::levelzero {

StatisticsLayer::StatisticsLayer(const StatisticsConfig& cfg, gits::MessageBus& msgBus)
    : Layer("StatisticsPlugin"),
      m_Cfg(cfg),
      m_Writer("LevelZero", msgBus),
      m_Subscriptions(
          msgBus, cfg.IsCapture, cfg.IsRecording, [this] { WriteResults(); }, [this] { Stop(); }) {}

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
  std::map<std::string, uint64_t> calls;
  {
    std::lock_guard<std::mutex> lock(m_Mutex);
    if (m_ResultsWritten) {
      return;
    }
    m_ResultsWritten = true;
    calls = std::move(m_CallsByName);
    for (std::size_t index = 0; index < COMMAND_INDEX_COUNT; ++index) {
      if (const uint64_t num = m_CallsAtStop[index]; num != 0) {
        calls[COMMAND_NAMES[index]] += num;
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

} // namespace gits::levelzero
