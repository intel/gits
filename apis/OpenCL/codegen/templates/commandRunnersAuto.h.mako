// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The runners of the OpenCL commands enabled for capture (see commandRunnersAuto.cpp): one
// for each command, which decodes the command from the stream and runs it. The Run()
// functions of the commands codegen/generator_player.py lists in CUSTOM_RUNNER_COMMANDS
// are written by hand, in commandRunnersCustom.cpp.

#pragma once

#include "commandCodersAuto.h"
#include "commandRunnerBase.h"
#include "commandsAuto.h"

namespace gits::opencl {

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
class ${cmd.name}Runner : public CommandRunnerBase {
public:
  ${cmd.name}Runner() : CommandRunnerBase("${cmd.name}") {}
  void Run() override;

protected:
  void DecodeFrom(const char* data) override {
    Decode(data, command);
  }

  ${cmd.name}Command command;
};

% endfor
% if guard:
#endif

% endif
% endfor
} // namespace gits::opencl
