// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "statusBar.h"

#include "baseContext.h"
#include "imgui.h"

namespace {
float g_StatusBarHeight = -1.0f;
}

namespace gits::gui {

float StatusBar::GetHeight() {
  if (g_StatusBarHeight <= 0.0f) {
    g_StatusBarHeight = ImGui::GetStyle().ItemSpacing.y + 1.0f + ImGui::GetFrameHeightWithSpacing();
  }
  return g_StatusBarHeight;
}

void StatusBar::Render() {
  const auto& message = BaseContext::GetBaseInstance().GetStatusMessage();

  ImGui::Separator();
  ImGui::SetCursorPosX(ImGui::GetStyle().ItemSpacing.x);
  ImGui::TextUnformatted(message.c_str());
}

} // namespace gits::gui
