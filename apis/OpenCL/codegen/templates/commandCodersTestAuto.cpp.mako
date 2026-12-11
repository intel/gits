// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// Round trips of every OpenCL command enabled for capture (see tests/commandCodersTest.h):
// a command filled with test data is encoded, decoded and encoded again.

#include "commandCodersTest.h"

#include "commandCodersAuto.h"
#include "commandSerializersAuto.h"

namespace gits::opencl {

namespace {

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
void RoundTrip_${cmd.name}(CoderTest& test) {
  ${cmd.name}Command command;
  test.Fill(static_cast<Command&>(command));
% for member in members[cmd.name]:
  test.Fill(command.${member.name});
% endfor
  ${cmd.name}Command decoded;
  test.RoundTrip("${cmd.name}", CommandId::${command_id_name(cmd)}, command, decoded,
                 ${cmd.name}CommandSerializer(command));
% for member in members[cmd.name]:
  test.Check("${cmd.name}", "${member.name}", \
Equal(command.${member.name}, decoded.${member.name}));
% endfor
}

% endfor
% if guard:
#endif

% endif
% endfor
} // namespace

unsigned RunCommandRoundTrips(CoderTest& test) {
  unsigned count = 0;
% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
  RoundTrip_${cmd.name}(test);
  ++count;
% endfor
% if guard:
#endif
% endif
% endfor
  return count;
}

} // namespace gits::opencl
