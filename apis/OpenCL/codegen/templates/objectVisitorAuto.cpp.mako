// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The objects of each command enabled for capture (see codegen/generator_subcapture.py), as
// codegen/handle_metadata.py states what the command does with them.

#include "objectVisitor.h"

#include "commandsAuto.h"

namespace gits::opencl {

void VisitObjects(const Command& command, ObjectVisitor& visitor) {
  switch (command.GetId()) {
% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
  case CommandId::${command_id_name(cmd)}: {
    const auto& c = static_cast<const ${cmd.name}Command&>(command);
% for line in visits[cmd.name]:
    ${line}
% endfor
    break;
  }
% endfor
% if guard:
#endif
% endif
% endfor
  default:
    break;
  }
}

} // namespace gits::opencl
