// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "logZeErrorLayer.h"

#include "log.h"

#include <cstdio>
#include <optional>
#include <string>

namespace gits::levelzero {

namespace {

std::string ResultText(ze_result_t result) {
  char text[16]{};
  std::snprintf(text, sizeof(text), "0x%X", static_cast<unsigned>(result));
  return text;
}

} // namespace

void LogZeErrorLayer::Pre(Command& command) {
  if (const std::optional<ze_result_t> recorded = command.GetResult()) {
    m_Recorded[command.m_Key] = *recorded;
  }
}

void LogZeErrorLayer::Post(Command& command) {
  const auto it = m_Recorded.find(command.m_Key);
  if (it == m_Recorded.end()) {
    return;
  }
  const ze_result_t recorded = it->second;
  m_Recorded.erase(it);
  const std::optional<ze_result_t> replayed = command.GetResult();
  if (!replayed || *replayed == ZE_RESULT_SUCCESS || *replayed == ZE_RESULT_NOT_READY ||
      *replayed == recorded) {
    return;
  }
  LOG_ERROR << command.m_Key << " " << command.GetName() << " failed in the replay with "
            << ResultText(*replayed) << "; it returned " << ResultText(recorded)
            << " when the stream was recorded.";
  Failures& failures = m_Failures[command.GetName()];
  if (failures.Count++ == 0) {
    failures.FirstKey = command.m_Key;
  }
}

void LogZeErrorLayer::LogSummary() const {
  if (m_Failures.empty()) {
    return;
  }
  std::string perCommand;
  for (const auto& [name, failures] : m_Failures) {
    perCommand += "\n  " + name + ": " + std::to_string(failures.Count) + " (first at command " +
                  std::to_string(failures.FirstKey) + ")";
  }
  LOG_ERROR << FailureCount() << " Level Zero command(s) failed in the replay with a result "
            << "other than the one they returned when the stream was recorded:" << perCommand;
}

uint64_t LogZeErrorLayer::FailureCount() const {
  uint64_t total = 0;
  for (const auto& [name, failures] : m_Failures) {
    total += failures.Count;
  }
  return total;
}

} // namespace gits::levelzero
