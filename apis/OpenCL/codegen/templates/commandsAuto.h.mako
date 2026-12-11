// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The classes of the OpenCL commands enabled for capture (see codegen/command_support.py
// and codegen/generator_layer_interface.py). A command object holds the arguments of one
// call in the form a stream keeps them: copies of what the pointers of the call pointed
// to, and keys for the objects.
//
// The constructor takes the parameters the command reads and copies them, so it runs
// before the driver is called. The members for what the command writes, and for its
// return value, are filled after the driver returned.

#pragma once

#include "arguments.h"
#include "clTypes.h"
#include "command.h"

#include <cstdint>

namespace gits::opencl {

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
class ${cmd.name}Command : public Command {
public:
  ${cmd.name}Command() : Command(CommandId::${command_id_name(cmd)}) {}
  ${'' if constructor_params[cmd.name] else 'explicit '}${cmd.name}Command(uint32_t threadId\
% for param in constructor_params[cmd.name]:
, ${param.declaration}\
% endfor
)
      : Command(CommandId::${command_id_name(cmd)}, threadId)\
% for member in members[cmd.name]:
% if member.initializer is not None:
,
        ${member.name}(${member.initializer})\
% endif
% endfor
 {}

  const char* GetName() const override {
    return "${cmd.name}";
  }
% if error_codes[cmd.name]:

  std::optional<cl_int> GetErrorCode() const override {
    return ${error_codes[cmd.name]};
  }
% endif

% for member in members[cmd.name]:
  ${member.type} ${member.name};
% endfor
};

% endfor
% if guard:
#endif

% endif
% endfor
} // namespace gits::opencl
