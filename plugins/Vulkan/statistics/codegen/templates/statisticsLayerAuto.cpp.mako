// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${header}

#include "statisticsLayerAuto.h"

namespace gits {
namespace vulkan {

std::vector<std::string> StatisticsLayer::GetCommandNames() {
  return {
%for command in commands:
      "${command.name}",
%endfor
      "CreateWindowMeta",
      "MappedDataMeta",
      "UpdateWindowMeta",
      "RestoreContentManifest",
      "RestoreContentData",
  };
}

%for command in commands:
<% define = get_define(command.platform) %>\
% if define:
#ifdef ${define}
% endif
void StatisticsLayer::Post(${command.name}Command& command) {
  m_StatisticsService.Command(${loop.index});
% if command.name == 'vkQueuePresentKHR':
  m_StatisticsService.Present();
% endif
}
% if define:
#endif
% endif
%endfor

} // namespace vulkan
} // namespace gits
