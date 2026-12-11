// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "logClErrorLayer.h"

#include "log.h"

#include <string>

namespace gits::opencl {

void LogClErrorLayer::Pre(Command& command) {
  if (const std::optional<cl_int> recorded = command.GetErrorCode()) {
    m_Recorded[command.m_Key] = *recorded;
  }
}

void LogClErrorLayer::Post(Command& command) {
  const auto it = m_Recorded.find(command.m_Key);
  if (it == m_Recorded.end()) {
    return;
  }
  const cl_int recorded = it->second;
  m_Recorded.erase(it);
  const std::optional<cl_int> replayed = command.GetErrorCode();
  if (!replayed || *replayed >= CL_SUCCESS || *replayed == recorded) {
    return;
  }
  LOG_ERROR << command.m_Key << " " << command.GetName() << " failed in the replay with "
            << *replayed << "; it returned " << recorded << " when the stream was recorded.";
  Failures& failures = m_Failures[command.GetName()];
  if (failures.Count++ == 0) {
    failures.FirstKey = command.m_Key;
  }
}

void LogClErrorLayer::LogSummary() const {
  if (m_Failures.empty()) {
    return;
  }
  std::string perCommand;
  for (const auto& [name, failures] : m_Failures) {
    perCommand += "\n  " + name + ": " + std::to_string(failures.Count) + " (first at command " +
                  std::to_string(failures.FirstKey) + ")";
  }
  LOG_ERROR << FailureCount() << " OpenCL command(s) failed in the replay with an error code "
            << "other than the one they returned when the stream was recorded:" << perCommand;
}

uint64_t LogClErrorLayer::FailureCount() const {
  uint64_t total = 0;
  for (const auto& [name, failures] : m_Failures) {
    total += failures.Count;
  }
  return total;
}

} // namespace gits::opencl
