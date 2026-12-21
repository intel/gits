// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "baseCommon.h"
#include "configMetadataAuto.h"

namespace gits::gui::config_options_gui_helpers {

void ConfigOptionHelpButton(const ConfigFieldMetadata& option);

// Renders the HUD checkbox for the given API. Renders nothing for APIs without a HUD.
// Returns true if the configuration changed.
bool Hud(GitsAction gitsAction, Api api);

bool Trace(GitsAction gitsAction, float indentation = 0.0f);

} // namespace gits::gui::config_options_gui_helpers
