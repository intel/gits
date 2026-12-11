// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// Identifiers of the OpenCL commands in a stream (see codegen/command_ids.py). Each
// enabled command has the number its allocation table gave it; the numbers never change.

#pragma once

namespace gits::opencl {

enum class CommandId {
  // gits::stream::ApiId::ID_OPENCL * 0x10000
  ID_META_BEGIN = ${f'0x{id_meta_begin:X}'},
  // A call of a command that is not enabled for capture (see commandsCustom.h).
  ID_META_UNSUPPORTED_COMMAND = ${f'0x{id_meta_unsupported_command:X}'},
  // Where a blocking call of an enqueue returned (see commandsCustom.h).
  ID_META_BLOCKING_CALL_RETURNED = ${f'0x{id_meta_blocking_call_returned:X}'},
  // What the host wrote to host or shared USM (see commandsCustom.h).
  ID_META_USM_MEMORY_UPDATE = ${f'0x{id_meta_usm_memory_update:X}'},
  // An event of a command that may write host or shared USM (see commandsCustom.h).
  ID_META_USM_WRITER_EVENT = ${f'0x{id_meta_usm_writer_event:X}'},
  // The contents of a buffer that the state restore of a subcapture writes (see
  // commandsCustom.h).
  ID_META_BUFFER_CONTENTS = ${f'0x{id_meta_buffer_contents:X}'},

  // ID_META_BEGIN + 0x500
  ID_CL_BEGIN = ${f'0x{id_cl_begin:X}'},
% for name, command_id in command_ids.items():
  ${name} = ${f'0x{command_id:X}'},
% endfor
% if supplementary_command_ids:

  // ID_CL_BEGIN + 0x4000
  ID_CL_SUPPLEMENTARY_BEGIN = ${f'0x{id_cl_supplementary_begin:X}'},
% for name, command_id in supplementary_command_ids.items():
  ${name} = ${f'0x{command_id:X}'},
% endfor
% endif
};

} // namespace gits::opencl
