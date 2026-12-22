// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "enumsAuto.h"

#include <functional>
#include <string>
#include <string_view>
#include <vector>

namespace gits {

// Called with every logged line, e.g. to publish it to the trace. Invoked on the thread that
// logged the message.
using ValidationListener = std::function<void(LogLevel severity, const std::string& line)>;

// Logs API validation messages (Vulkan validation layer, D3D12 debug layer) in the same way
// for every API and process: filters by severity, writes one line to the GITS log and passes it
// to the registered listeners. Thread-safe; messages arrive from driver callback threads.
class ValidationLog {
public:
  // Messages below minSeverity are not logged. Logged messages are written to the GITS log when
  // writeToLog is set, and are always passed to the listeners.
  ValidationLog(ApiBool api, LogLevel minSeverity, bool writeToLog);

  bool IsLogged(LogLevel severity) const;

  // Registers a listener that receives every logged line. Not thread-safe with Log, add
  // listeners before the first message can arrive.
  void AddListener(ValidationListener listener);

  // Writes "[<API>][<Severity>][<messageId>] <text>". Returns whether the message was logged.
  bool Log(LogLevel severity, std::string_view messageId, std::string_view text);

private:
  void Write(LogLevel severity, const std::string& line);

  ApiBool m_Api{};
  std::vector<ValidationListener> m_Listeners;
  LogLevel m_MinSeverity{};
  bool m_WriteToLog{};
};

} // namespace gits
