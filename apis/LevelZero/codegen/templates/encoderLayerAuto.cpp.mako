// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

#include "encoderLayerAuto.h"

#include "captureManager.h"
#include "commandSerializersAuto.h"

namespace gits::levelzero {

% for cmd in commands:
void EncoderLayer::Post(${cmd.name}Command& command) {
  m_Manager.RecordCommand(command, new ${cmd.name}CommandSerializer(command));
}

% endfor
% for name in custom_commands:
void EncoderLayer::Post(${name}& command) {
  m_Manager.RecordCommand(command, new ${name}Serializer(command));
}

% endfor
} // namespace gits::levelzero
