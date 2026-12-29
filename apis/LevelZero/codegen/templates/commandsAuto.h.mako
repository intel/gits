// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The classes of the Level Zero commands enabled for capture (see codegen/command_support.py
// and codegen/generator_layer_interface.py). A command object holds the arguments of one
// call in the form a stream keeps them: copies of what the pointers of the call pointed
// to, and keys for the objects.
//
// The constructor takes the parameters the command reads and copies them, so it runs
// before the driver is called. CaptureWritten copies what the command wrote, after the
// call succeeded; the return value is filled after the call.

#pragma once

#include "arguments.h"
#include "command.h"
#include "customArguments.h"
#include "structuresAuto.h"
#include "zeTypes.h"

#include <cstdint>
#include <optional>

namespace gits::levelzero {

% for cmd in commands:
<%
    params = constructor_params[cmd.name]
    initialized = [member for member in members[cmd.name] if member.initializer is not None]
    written = [member for member in members[cmd.name] if member.written is not None]
%>\
class ${cmd.name}Command : public Command {
public:
  ${cmd.name}Command() : Command(CommandId::${command_id_name(cmd)}) {}
  ${'' if params else 'explicit '}${cmd.name}Command(uint32_t threadId\
% for param in params:
, ${param.declaration}\
% endfor
)
      : Command(CommandId::${command_id_name(cmd)}, threadId)\
% for member in initialized:
,
        ${member.name}(${member.initializer})\
% endfor
 {}

  const char* GetName() const override {
    return "${cmd.name}";
  }
% if cmd.returns_result:

  std::optional<ze_result_t> GetResult() const override {
    return m_Return.Value;
  }
% endif
% if written:

  void CaptureWritten(\
% for index, param in enumerate(written_params[cmd.name]):
${'' if index == 0 else ', '}${param.declaration}\
% endfor
) {
% for member in written:
    ${member.name} = ${member.type}(${member.written});
% endfor
  }
% endif

% for member in members[cmd.name]:
  ${member.type} ${member.name};
% endfor
};

% endfor
} // namespace gits::levelzero
