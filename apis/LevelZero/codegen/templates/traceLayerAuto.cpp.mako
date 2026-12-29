// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

#include "traceLayerAuto.h"

namespace gits::levelzero {

namespace {

// Each printer has a name of its own: one set of overloads for all commands would make
// every call resolve against all of them.
% for cmd in commands:
void Print${cmd.name}(FastOStream& stream,
                      std::mutex& mutex,
                      bool flush,
                      const ${cmd.name}Command& command) {
  CommandPrinter printer(stream, mutex, command);
% for statement in print_statements[cmd.name]:
  ${statement}
% endfor
  printer.Finish(flush);
}

% endfor
} // namespace

% for cmd in commands:
void TraceLayer::Pre(${cmd.name}Command& command) {
  Print${cmd.name}(m_PreStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Post(${cmd.name}Command& command) {
  Print${cmd.name}(m_PostStream, m_Mutex, m_Flush, command);
}

% endfor
} // namespace gits::levelzero
