// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "validationLog.h"
#include "log.h"

#include <memory>

namespace gits {

namespace {

const char* SeverityName(LogLevel severity) {
  switch (severity) {
  case LogLevel::ERR:
    return "E";
  case LogLevel::WARN:
    return "W";
  case LogLevel::INFO:
    return "I";
  case LogLevel::TRACE:
    return "V";
  default:
    break;
  }
  return "Unknown";
}

const char* ApiName(ApiBool api) {
  switch (api) {
  case ApiBool::VK:
    return "Vulkan";
  case ApiBool::DX:
    return "DX12";
  case ApiBool::OGL:
    return "OpenGL";
  case ApiBool::NOT_SET:
    break;
  }
  return "Unknown";
}

} // namespace

ValidationLog::ValidationLog(ApiBool api, LogLevel minSeverity, bool writeToLog)
    : m_Api(api), m_MinSeverity(minSeverity), m_WriteToLog(writeToLog) {}

void ValidationLog::AddListener(ValidationListener listener) {
  m_Listeners.push_back(std::move(listener));
}

bool ValidationLog::IsLogged(LogLevel severity) const {
  return severity >= m_MinSeverity;
}

bool ValidationLog::Log(LogLevel severity, std::string_view messageId, std::string_view text) {
  if (!IsLogged(severity)) {
    return false;
  }

  std::string line = "[";
  line.append(ApiName(m_Api)).append("][").append(SeverityName(severity)).append("][");
  line.append(messageId).append("] ").append(text);
  Write(severity, line);
  return true;
}

void ValidationLog::Write(LogLevel severity, const std::string& line) {
  if (m_WriteToLog) {
    switch (severity) {
    case LogLevel::ERR:
      LOG_ERROR << line;
      break;
    case LogLevel::WARN:
      LOG_WARNING << line;
      break;
    case LogLevel::INFO:
      LOG_INFO << line;
      break;
    default:
      LOG_TRACE << line;
      break;
    }
  }

  for (const auto& listener : m_Listeners) {
    listener(severity, line);
  }
}

} // namespace gits
