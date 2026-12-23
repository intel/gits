// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "basePanel.h"
#include "imgui.h"
#include "uiLog.h"

#include <set>

namespace gits::gui {

class LogPanel final : public BasePanel {
public:
  LogPanel();
  void Render() override;

private:
  bool RenderFilters();
  bool RenderSearch();
  void RenderTable();
  std::string VisibleText(bool selectedOnly = false) const;

  std::vector<UiLogEntry> m_Rows;
  std::vector<size_t> m_Visible;
  ImGuiSelectionBasicStorage m_Selection;
  std::vector<float> m_RowHeights;
  float m_MessageWidth = 0;
  float m_FontSize = 0;
  std::set<std::string> m_Sources;
  std::string m_Source;
  int m_Severity;
  bool m_IncludeHigher;
  bool m_ShowSearch;
  bool m_FocusSearch;
  char m_SearchText[256];
};

} // namespace gits::gui
