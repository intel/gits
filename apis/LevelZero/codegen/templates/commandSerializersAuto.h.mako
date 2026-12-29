// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The serializers of the Level Zero commands: each one lays its command out for the stream
// when it is constructed (see commandCodersAuto.h).

#pragma once

#include "commandSerializer.h"
#include "commandsAuto.h"

namespace gits::levelzero {

% for cmd in commands:
class ${cmd.name}CommandSerializer : public stream::CommandSerializer {
public:
  explicit ${cmd.name}CommandSerializer(const ${cmd.name}Command& command);

  unsigned Id() const override {
    return static_cast<unsigned>(CommandId::${command_id_name(cmd)});
  }
};

% endfor
} // namespace gits::levelzero
