// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

#include "commandSerializersAuto.h"

#include "commandCodersAuto.h"

namespace gits::opencl {

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
${cmd.name}CommandSerializer::${cmd.name}CommandSerializer(const ${cmd.name}Command& command) {
  m_DataSize = GetSize(command);
  m_Data.reset(new char[static_cast<size_t>(m_DataSize)]);
  Encode(command, m_Data.get());
}

% endfor
% if guard:
#endif

% endif
% endfor
} // namespace gits::opencl
