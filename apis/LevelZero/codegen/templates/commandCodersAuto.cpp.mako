// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The layout of the Level Zero commands in a stream: the key of the command, the thread that
// made the call, the arguments in the order of the parameters, then the return value.
// argumentCoders.h lays out each argument. For every command GetSize gives the number of
// bytes Encode writes, and Decode reads what Encode wrote.

#include "commandCodersAuto.h"

namespace gits::levelzero {

% for cmd in commands:
uint64_t GetSize(const ${cmd.name}Command& command) {
  return GetSize(command.m_Key) + GetSize(command.m_ThreadId)\
% for member in members[cmd.name]:
 +
         GetSize(command.${member.name})\
% endfor
;
}

void Encode(const ${cmd.name}Command& command, char* dest) {
  uint64_t offset = 0;
  Encode(dest, offset, command.m_Key);
  Encode(dest, offset, command.m_ThreadId);
% for member in members[cmd.name]:
  Encode(dest, offset, command.${member.name});
% endfor
}

void Decode(DecodeCursor& src, ${cmd.name}Command& command) {
  Decode(src, command.m_Key);
  Decode(src, command.m_ThreadId);
% for member in members[cmd.name]:
  Decode(src, command.${member.name});
% endfor
}

% endfor
} // namespace gits::levelzero
