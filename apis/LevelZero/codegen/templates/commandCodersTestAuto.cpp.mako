// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// Round trips of every Level Zero command enabled for capture (see tests/commandCodersTest.h):
// a command filled with test data is encoded, decoded and encoded again. The structures and
// the chains are filled by the functions below, which the argument classes of
// commandCodersTest.h call.

#include "commandCodersTest.h"

#include "commandCodersAuto.h"
#include "commandSerializersAuto.h"

#include <memory>

namespace gits::levelzero {

% for structure in structures:
void Fill(CoderTest& test, Structure<${structure.name}>& arg, unsigned depth);
% endfor
% for enumeration in structure_types:
void Fill(CoderTest& test, ChainArgument<${enumeration.name}>& arg, unsigned depth);
% endfor

% for structure in structures:
% if structure.plain:
void Fill(CoderTest& test, Structure<${structure.name}>& arg, unsigned /*depth*/) {
  test.FillBytes(&arg.m_Value, sizeof(arg.m_Value));
}
% else:
void Fill(CoderTest& test, Structure<${structure.name}>& arg, unsigned depth) {
% for member in structure.members:
  Fill(test, arg.${member.name}, depth + 1);
% endfor
% if structure.stype is not None:
  arg.m_stype.Value = ${structure.stype};
% endif
}
% endif

% endfor
% for enumeration in structure_types:
<% captured = enumeration.captured_structures %>\
void Fill(CoderTest& test, ChainArgument<${enumeration.name}>& arg, unsigned depth) {
  arg.Next.reset();
% if captured:
  if (!test.Chained(depth)) {
    return;
  }
  switch (test.Next() % ${len(captured)}) {
% for index, name in enumerate(captured):
  case ${index}: {
    auto node = std::make_unique<ChainNodeOf<${name}>>();
    Fill(test, node->Value, depth + 1);
    arg.Next = std::move(node);
    break;
  }
% endfor
  default:
    break;
  }
% else:
  (void)test;
  (void)depth;
% endif
}

% endfor
namespace {

% for cmd in commands:
void RoundTrip_${cmd.name}(CoderTest& test) {
  ${cmd.name}Command command;
  test.Fill(static_cast<Command&>(command));
% for member in members[cmd.name]:
  Fill(test, command.${member.name}, 0);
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
} // namespace

unsigned RunCommandRoundTrips(CoderTest& test) {
  unsigned count = 0;
% for cmd in commands:
  RoundTrip_${cmd.name}(test);
  ++count;
% endfor
  return count;
}

} // namespace gits::levelzero
