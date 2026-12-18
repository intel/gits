// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

${AUTO_GENERATED_HEADER}

#pragma once

#include "layerAuto.h"
#include "messageBus.h"
#include "statisticsService.h"

#include <string>
#include <vector>

namespace gits::opengl {

class StatisticsLayer : public Layer {
public:
  StatisticsLayer(const StatisticsConfig& cfg, gits::MessageBus& msgBus);
  ~StatisticsLayer() override {}
  StatisticsLayer(const StatisticsLayer&) = delete;
  StatisticsLayer& operator=(const StatisticsLayer&) = delete;

  bool ObservesStream() const override;
  void Written(const stream::CommandSerializer& serializer) override;
  bool UsesCommandArguments() const override {
    return false;
  }

  void Post(MappedDataMetaCommand& command) override;
  void Post(WindowGeometryMetaCommand& command) override;
  void Post(ClientArraysMetaCommand& command) override;
  void Post(UniformArrayMetaCommand& command) override;
  void Post(MappedTextureDataMetaCommand& command) override;
  void Post(PixelFormatMetaCommand& command) override;
  void Post(UnsupportedCommand& command) override;
% for cmd in commands:
% if cmd.enabled:
  void Post(${cmd.name}Command& command) override;
% endif
% endfor

private:
  // The index of each command in GetCommandNames: the commands of the API in their order, enabled
  // or not, then the meta commands.
  enum CommandIndex : unsigned {
    MAPPED_DATA_META = ${len(commands)},
    WINDOW_GEOMETRY_META,
    CLIENT_ARRAYS_META,
    UNIFORM_ARRAY_META,
    MAPPED_TEXTURE_DATA_META,
    PIXEL_FORMAT_META,
  };
  static std::vector<std::string> GetCommandNames();

  StatisticsService m_StatisticsService;
};

} // namespace gits::opengl
