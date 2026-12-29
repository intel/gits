// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// Identifiers of the Level Zero commands in a stream (see codegen/command_ids.py). Each
// enabled command has the number its allocation table gave it; the numbers never change.

#pragma once

namespace gits::levelzero {

enum class CommandId {
  // gits::stream::ApiId::ID_LEVELZERO * 0x10000
  ID_META_BEGIN = ${f'0x{id_meta_begin:X}'},
  // A call of a command that is not enabled for capture (see commandsCustom.h).
  ID_META_UNSUPPORTED_COMMAND = ${f'0x{id_meta_unsupported_command:X}'},
  // What the host wrote to memory it writes without a command (see commandsCustom.h).
  ID_META_MEMORY_UPDATE = ${f'0x{id_meta_memory_update:X}'},
  // Where a call that waits for its work on the device returned (see commandsCustom.h).
  ID_META_BLOCKING_CALL_RETURNED = ${f'0x{id_meta_blocking_call_returned:X}'},

  // ID_META_BEGIN + 0x500
  ID_LEVELZERO_BEGIN = ${f'0x{id_levelzero_begin:X}'},
% for name, command_id in command_ids.items():
  ${name} = ${f'0x{command_id:X}'},
% endfor
};

} // namespace gits::levelzero
