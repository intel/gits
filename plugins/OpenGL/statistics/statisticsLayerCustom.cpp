// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "statisticsLayerAuto.h"

namespace gits::opengl {

StatisticsLayer::StatisticsLayer(const StatisticsConfig& cfg, gits::MessageBus& msgBus)
    : Layer("StatisticsPlugin"), m_StatisticsService(cfg, msgBus, GetCommandNames()) {}

bool StatisticsLayer::ObservesStream() const {
  return m_StatisticsService.CountsWrittenCommands();
}

void StatisticsLayer::Post(MappedDataMetaCommand& command) {
  m_StatisticsService.Command(MAPPED_DATA_META, command.m_Key);
}

void StatisticsLayer::Post(WindowGeometryMetaCommand& command) {
  m_StatisticsService.Command(WINDOW_GEOMETRY_META, command.m_Key);
}

void StatisticsLayer::Post(ClientArraysMetaCommand& command) {
  m_StatisticsService.Command(CLIENT_ARRAYS_META, command.m_Key);
}

void StatisticsLayer::Post(UniformArrayMetaCommand& command) {
  m_StatisticsService.Command(UNIFORM_ARRAY_META, command.m_Key);
}

void StatisticsLayer::Post(MappedTextureDataMetaCommand& command) {
  m_StatisticsService.Command(MAPPED_TEXTURE_DATA_META, command.m_Key);
}

void StatisticsLayer::Post(PixelFormatMetaCommand& command) {
  m_StatisticsService.Command(PIXEL_FORMAT_META, command.m_Key);
}

void StatisticsLayer::Post(UnsupportedCommand& command) {
  m_StatisticsService.Command(command.GetName(), command.m_Key);
}

} // namespace gits::opengl
