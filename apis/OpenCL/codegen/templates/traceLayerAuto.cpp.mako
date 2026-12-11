// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

#include "traceLayerAuto.h"

namespace gits::opencl {

namespace {

// The names the registry gives the values of the arguments.
% for table in enum_tables:
constexpr EnumName ${table.constant}[] = {
% for number, name in table.values:
    {${cpp_number(number)}, "${name}"},
% endfor
};

% endfor
// Each printer has a name of its own: one set of overloads for all commands would make
// every call resolve against all of them.
% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
void Print${cmd.name}(FastOStream& stream,
                      std::mutex& mutex,
                      bool flush,
                      const ${cmd.name}Command& command) {
  CommandPrinter printer(stream, mutex, command, "${cmd.name}");
% for statement in print_statements[cmd.name]:
  ${statement}
% endfor
  printer.Finish(flush);
}

% endfor
% if guard:
#endif

% endif
% endfor
} // namespace

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
void TraceLayer::Pre(${cmd.name}Command& command) {
  Print${cmd.name}(m_PreStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Post(${cmd.name}Command& command) {
  Print${cmd.name}(m_PostStream, m_Mutex, m_Flush, command);
}

% endfor
% if guard:
#endif

% endif
% endfor
} // namespace gits::opencl
