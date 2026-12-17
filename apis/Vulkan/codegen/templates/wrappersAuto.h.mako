// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${header}

#pragma once

#include "vulkanHeader2.h"

#include <unordered_map>
#include <string>
#include <string_view>

namespace gits {
namespace vulkan {

% for command in commands:
<% define = get_define(command.platform) %>\
% if define:
#ifdef ${define}
% endif
${command.return_type} ${command.name}Wrapper(
    % for param in command.params:
    ${param.full_type}${',' if not loop.last else ''}
    % endfor
    );
% if define:
#endif
% endif

% endfor

const std::unordered_map<std::string, PFN_vkVoidFunction> g_FunctionWrappers = {
% for command in commands:
<% define = get_define(command.platform) %>\
% if define:
#ifdef ${define}
% endif
  {"${command.name}", reinterpret_cast<PFN_vkVoidFunction>(${command.name}Wrapper)},
% if define:
#endif
% endif
% endfor
};

% for command in commands:
% if command.dispatch_level == 'device':
<% define = get_define(command.platform) %>\
% if define:
#ifdef ${define}
% endif
${command.return_type} ${command.name}Dispatch(
    % for param in command.params:
    ${param.full_type}${',' if not loop.last else ''}
    % endfor
    );
% if define:
#endif
% endif

% endif
% endfor
// The device-level commands, each with a function that calls the driver through the dispatch
// table of the device that owns its first parameter.
const std::unordered_map<std::string_view, PFN_vkVoidFunction> g_DeviceDispatchFunctions = {
% for command in commands:
% if command.dispatch_level == 'device':
<% define = get_define(command.platform) %>\
% if define:
#ifdef ${define}
% endif
  {"${command.name}", reinterpret_cast<PFN_vkVoidFunction>(${command.name}Dispatch)},
% if define:
#endif
% endif
% endif
% endfor
};

} // namespace vulkan
} // namespace gits
