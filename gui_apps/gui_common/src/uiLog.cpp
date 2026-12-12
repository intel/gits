// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "uiLog.h"

#include <cstdio>
#include <string_view>
#include <utility>

namespace gits::gui {

std::string UiLogTime(const plog::util::Time& time) {
  std::tm local{};
  plog::util::localtime_s(&local, &time.time);
  char text[32];
  std::snprintf(text, sizeof(text), "%02d:%02d:%02d.%03u", local.tm_hour, local.tm_min,
                local.tm_sec, static_cast<unsigned>(time.millitm));
  return text;
}

UiLogEntry ExternalLogEntry(const std::string& source, std::string line) {
  if (!line.empty() && line.back() == '\r') {
    line.pop_back();
  }
  std::string_view text(line);
  constexpr std::string_view separator = " - ";
  if (text.size() > 26 && text[4] == '-' && text[7] == '-' && text[10] == ' ' && text[13] == ':' &&
      text[16] == ':' && text[19] == '.' && text.substr(23, 3) == separator) {
    const auto end = text.find(separator, 26);
    if (end != text.npos) {
      const auto label = text.substr(26, end - 26);
      constexpr std::pair<std::string_view, plog::Severity> levels[] = {
          {"ERROR", plog::error}, {"FATAL", plog::fatal}, {"WARNING", plog::warning},
          {"INFO", plog::info},   {"TRACE", plog::debug}, {"NONE", plog::none}};
      for (const auto& [name, severity] : levels) {
        if (label == name) {
          return {severity, source, line.substr(end + separator.size()), line.substr(11, 12)};
        }
      }
    }
  }
  plog::util::Time now;
  plog::util::ftime(&now);
  return {plog::info, source, std::move(line), UiLogTime(now)};
}

void UiLogQueue::Append(UiLogEntry entry) {
  std::lock_guard lock(m_Mutex);
  m_Pending.push_back(std::move(entry));
}

std::vector<UiLogEntry> UiLogQueue::Drain() {
  std::lock_guard lock(m_Mutex);
  std::vector<UiLogEntry> entries;
  entries.swap(m_Pending);
  return entries;
}

} // namespace gits::gui
