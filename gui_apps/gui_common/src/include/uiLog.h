// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <cstdarg>
#include <plog/Severity.h>
#include <plog/Util.h>
#include <mutex>
#include <string>
#include <vector>

namespace gits::gui {

std::string UiLogTime(const plog::util::Time& time);

struct UiLogEntry {
  plog::Severity Severity;
  std::string Source;
  std::string Message;
  std::string Time;
};

UiLogEntry ExternalLogEntry(const std::string& source, std::string line);

class UiLogQueue {
public:
  void Append(UiLogEntry entry);
  std::vector<UiLogEntry> Drain();

private:
  std::mutex m_Mutex;
  std::vector<UiLogEntry> m_Pending;
};

} // namespace gits::gui
