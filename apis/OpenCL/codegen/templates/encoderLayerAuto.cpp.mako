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
#include "commandsCustom.h"

namespace gits::opencl {

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
void EncoderLayer::Post(${cmd.name}Command& command) {
  m_Manager.RecordCommand(command, new ${cmd.name}CommandSerializer(command));
}

% endfor
% if guard:
#endif

% endif
% endfor
void EncoderLayer::Post(UnsupportedCommand& command) {
  m_Manager.RecordCommand(command, new UnsupportedCommandSerializer(command));
}

void EncoderLayer::Post(BlockingCallReturnedCommand& command) {
  m_Manager.RecordCommand(command, new BlockingCallReturnedCommandSerializer(command));
}

void EncoderLayer::Post(UsmMemoryUpdateCommand& command) {
  m_Manager.RecordCommand(command, new UsmMemoryUpdateCommandSerializer(command));
}

void EncoderLayer::Post(UsmWriterEventCommand& command) {
  m_Manager.RecordCommand(command, new UsmWriterEventCommandSerializer(command));
}

} // namespace gits::opencl
