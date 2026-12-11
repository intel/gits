// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${header}

#pragma once

#include "commandId.h"

namespace gits {
namespace vulkan {

enum class CommandId {
  ID_INIT_START = static_cast<int>(stream::CommonCommandId::ID_INIT_START),
  ID_INIT_END = static_cast<int>(stream::CommonCommandId::ID_INIT_END),
  ID_FRAME_END = static_cast<int>(stream::CommonCommandId::ID_FRAME_END),
  ID_MARKER_UINT64 = static_cast<int>(stream::CommonCommandId::ID_MARKER_UINT64),

  // gits::ApiId::ID_VULKAN * 0x10000 = 0xe0000
  ID_META_BEGIN = 0xe0000,
  ID_META_CREATE_WINDOW = 0xe0001,
  ID_META_MAPPED_DATA = 0xe0002,
  ID_META_UPDATE_WINDOW = 0xe0003,
  ID_META_RESTORE_CONTENT_MANIFEST = 0xe0004,
  ID_META_RESTORE_CONTENT_DATA = 0xe0005,
  // ID_META_RESERVED_E0006 = 0xe0006,
  ID_META_IMPORTED_HANDLE = 0xe000e,

  ID_COMMON_BEGIN = 0xe0500,
  %for cmd_name, cmd_id in command_ids.items():
  ${f'{cmd_name} = 0x{cmd_id:X},'}
  %endfor


  ID_END
};

} // namespace vulkan
} // namespace gits
