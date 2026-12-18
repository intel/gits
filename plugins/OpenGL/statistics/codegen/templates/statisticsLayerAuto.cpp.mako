// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

${AUTO_GENERATED_HEADER}

#include "statisticsLayerAuto.h"

namespace gits::opengl {

std::vector<std::string> StatisticsLayer::GetCommandNames() {
  return {
% for cmd in commands:
      "${cmd.name}",
% endfor
      "MappedDataMeta",
      "WindowGeometryMeta",
      "ClientArraysMeta",
      "UniformArrayMeta",
      "MappedTextureDataMeta",
      "PixelFormatMeta",
  };
}

void StatisticsLayer::Written(const stream::CommandSerializer& serializer) {
  switch (static_cast<CommandId>(serializer.Id())) {
  case CommandId::ID_FRAME_END:
    m_StatisticsService.WrittenFrameEnd();
    break;
  case CommandId::ID_META_UNSUPPORTED_COMMAND: {
    UnsupportedCommand command;
    Decode(serializer.Data(), command);
    m_StatisticsService.WrittenCommand(command.GetName());
    break;
  }
  case CommandId::ID_META_MAPPED_DATA:
    m_StatisticsService.WrittenCommand(MAPPED_DATA_META);
    break;
  case CommandId::ID_META_WINDOW_GEOMETRY:
    m_StatisticsService.WrittenCommand(WINDOW_GEOMETRY_META);
    break;
  case CommandId::ID_META_CLIENT_ARRAYS:
    m_StatisticsService.WrittenCommand(CLIENT_ARRAYS_META);
    break;
  case CommandId::ID_META_UNIFORM_ARRAY:
    m_StatisticsService.WrittenCommand(UNIFORM_ARRAY_META);
    break;
  case CommandId::ID_META_MAPPED_TEXTURE_DATA:
    m_StatisticsService.WrittenCommand(MAPPED_TEXTURE_DATA_META);
    break;
  case CommandId::ID_META_PIXEL_FORMAT:
    m_StatisticsService.WrittenCommand(PIXEL_FORMAT_META);
    break;
% for cmd in commands:
% if cmd.enabled:
  case CommandId::ID_${cmd.name.upper()}:
    m_StatisticsService.WrittenCommand(${loop.index});
    break;
% endif
% endfor
  default:
    // The commands of the other APIs of the stream.
    break;
  }
}

% for cmd in commands:
% if cmd.enabled:
void StatisticsLayer::Post(${cmd.name}Command& command) {
  m_StatisticsService.Command(${loop.index}, command.m_Key);
% if cmd.name in frame_end_commands:
% if has_return_member(cmd):
  if (!command.m_Skip && command.m_Return.Value != 0) {
% else:
  if (!command.m_Skip) {
% endif
    m_StatisticsService.SwapBuffers();
  }
% endif
}

% endif
% endfor
} // namespace gits::opengl
