// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "command.h"
#include "fastOStream.h"
#include "printArguments.h"

#include <mutex>

namespace gits::levelzero {

// Prints one command as a line of a trace: its key, the thread that made the call, its
// name, its arguments and its return value. Holds the lock of the trace files while it
// exists.
class CommandPrinter {
public:
  CommandPrinter(FastOStream& stream, std::mutex& mutex, const Command& command);

  // The stream to print the next argument to.
  FastOStream& Next() {
    if (m_HasArgument) {
      m_Stream << ", ";
    }
    m_HasArgument = true;
    return m_Stream;
  }

  // The stream to print the return value to, after the arguments.
  FastOStream& Result() {
    m_Stream << ") = ";
    m_HasResult = true;
    return m_Stream;
  }

  void Finish(bool flush);

private:
  FastOStream& m_Stream;
  std::unique_lock<std::mutex> m_Lock;
  bool m_HasArgument{};
  bool m_HasResult{};
};

} // namespace gits::levelzero
