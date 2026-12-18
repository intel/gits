// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${header}

#pragma once

#include "layerAuto.h"
#include "commandsAuto.h"
#include "commandsCustom.h"
#include "messageBus.h"
#include "statisticsService.h"

#include <string>
#include <vector>

namespace gits {
namespace vulkan {

class StatisticsLayer : public Layer {
public:
  StatisticsLayer(const StatisticsConfig& cfg, gits::MessageBus& msgBus);
  ~StatisticsLayer() {}
  StatisticsLayer(const StatisticsLayer&) = delete;
  StatisticsLayer& operator=(const StatisticsLayer&) = delete;

  bool UsesHandleKeys() const override {
    return false;
  }
  bool UsesCommandKeys() const override {
    return false;
  }

  void Post(StateRestoreBeginCommand& c) override;
  void Post(StateRestoreEndCommand& c) override;
  void Post(MarkerUInt64Command& c) override;
  void Post(CreateWindowMetaCommand& command) override;
  void Post(MappedDataMetaCommand& command) override;
  void Post(UpdateWindowMetaCommand& command) override;
  void Post(RestoreContentManifestCommand& command) override;
  void Post(RestoreContentDataCommand& command) override;
  %for command in commands:
  <% define = get_define(command.platform) %>\
  % if define:
  #ifdef ${define}
  % endif
  void Post(${command.name}Command& command) override;
  % if define:
  #endif
  % endif
  %endfor

private:
  // The index of each command in GetCommandNames: the commands of the API in their order, then the
  // meta commands, then the internal commands.
  enum CommandIndex : unsigned {
    CREATE_WINDOW_META = ${len(commands)},
    MAPPED_DATA_META,
    UPDATE_WINDOW_META,
    RESTORE_CONTENT_MANIFEST,
    RESTORE_CONTENT_DATA,
  };
  static std::vector<std::string> GetCommandNames();

  StatisticsService m_StatisticsService;
};

} // namespace vulkan
} // namespace gits
