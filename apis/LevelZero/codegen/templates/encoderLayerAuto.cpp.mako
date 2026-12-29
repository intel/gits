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
void EncoderLayer::Post(UnsupportedCommand& command) {
  m_Manager.RecordCommand(command, new UnsupportedCommandSerializer(command));
}

} // namespace gits::levelzero
