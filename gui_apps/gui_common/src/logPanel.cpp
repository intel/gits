// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "logPanel.h"

#include "baseContext.h"
#include "baseLabels.h"
#include "guiActions.h"
#include "IconsMaterialDesignIcons.h"
#include "imgui.h"

#include <algorithm>
#include <cctype>
#include <sstream>
#include <string_view>
#include <utility>

namespace gits::gui {
namespace {
constexpr int AllSeverities = -1;

bool MatchesMessage(std::string_view message, std::string_view query) {
  return query.empty() || std::search(message.begin(), message.end(), query.begin(), query.end(),
                                      [](unsigned char left, unsigned char right) {
                                        return std::tolower(left) == std::tolower(right);
                                      }) != message.end();
}

bool MatchesSeverity(plog::Severity severity, int selected, bool includeHigher) {
  return selected == AllSeverities || severity == selected ||
         (includeHigher && severity >= plog::fatal && severity < selected);
}

const char* SeverityLabel(int severity) {
  return severity == AllSeverities ? "All"
                                   : plog::severityToString(static_cast<plog::Severity>(severity));
}
} // namespace

LogPanel::LogPanel()
    : m_Severity(AllSeverities),
      m_IncludeHigher(false),
      m_ShowSearch(false),
      m_FocusSearch(false),
      m_SearchText{} {}

void LogPanel::Render() {
  auto& context = BaseContext::GetBaseInstance();
  size_t first = m_Rows.size();
  for (auto& row : context.DrainLogEntries()) {
    m_Sources.insert(row.Source);
    m_Rows.push_back(std::move(row));
  }
  bool filtersChanged = false;
  bool exportRequested = false;
  bool emailRequested = false;
  const float sourceWidth =
      std::min(14.0f * ImGui::GetFontSize(), 0.35f * ImGui::GetContentRegionAvail().x);
  if (ImGui::BeginTable("LogToolbar", 3,
                        ImGuiTableFlags_BordersInnerV | ImGuiTableFlags_NoPadOuterX)) {
    const auto& style = ImGui::GetStyle();
    const float actionsWidth = ImGui::CalcTextSize(ICON_MDI_CONTENT_COPY).x +
                               ImGui::CalcTextSize(ICON_MDI_EXPORT).x +
                               ImGui::CalcTextSize(ICON_MDI_EMAIL_ARROW_RIGHT).x +
                               6 * style.FramePadding.x + 2 * style.ItemSpacing.x;
    ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthFixed, sourceWidth);
    ImGui::TableSetupColumn("Severity", ImGuiTableColumnFlags_WidthStretch, 1.4f);
    ImGui::TableSetupColumn("Actions", ImGuiTableColumnFlags_WidthFixed, actionsWidth);
    ImGui::TableNextRow();
    filtersChanged = RenderFilters();
    ImGui::TableNextColumn();
    ImGui::BeginDisabled(m_Selection.Size == 0);
    if (ImGui::Button(ICON_MDI_CONTENT_COPY "##Copy")) {
      ImGui::SetClipboardText(VisibleText(true).c_str());
    }
    ImGui::SetItemTooltip("Copy selected rows (Ctrl+C)");
    ImGui::EndDisabled();
    ImGui::SameLine();
    exportRequested = ImGui::Button(ICON_MDI_EXPORT "##Export");
    ImGui::SetItemTooltip("Export");
    ImGui::SameLine();
    emailRequested = ImGui::Button(ICON_MDI_EMAIL_ARROW_RIGHT "##Email");
    ImGui::SetItemTooltip("Send by email");
    ImGui::EndTable();
  }
  if (m_ShowSearch && RenderSearch()) {
    filtersChanged = true;
  }
  if (filtersChanged) {
    first = 0;
    m_Visible.clear();
    m_Selection.Clear();
    m_RowHeights.clear();
  }
  const std::string_view query(m_SearchText);
  for (size_t index = first; index < m_Rows.size(); ++index) {
    const auto& row = m_Rows[index];
    if (MatchesSeverity(row.Severity, m_Severity, m_IncludeHigher) &&
        (m_Source.empty() || m_Source == row.Source) && MatchesMessage(row.Message, query)) {
      m_Visible.push_back(index);
    }
  }
  if (exportRequested) {
    context.ExportLog(VisibleText());
  }
  if (emailRequested) {
    gui_actions::SendLogByEmail(
        Labels::EMAIL_LOG_RECIPIENT, Labels::EMAIL_GITS_LOG_SUBJECT,
        gui_actions::CreateEmailBodyWithLog(Labels::EMAIL_GITS_LOG_BODY_HEADER, VisibleText()));
  }
  RenderTable();
}

bool LogPanel::RenderFilters() {
  bool changed = false;
  ImGui::TableNextColumn();
  if (ImGui::Button(ICON_MDI_MAGNIFY "##MessageSearch")) {
    m_ShowSearch = !m_ShowSearch;
    m_FocusSearch = m_ShowSearch;
    if (!m_ShowSearch && m_SearchText[0] != '\0') {
      m_SearchText[0] = '\0';
      changed = true;
    }
  }
  ImGui::SetItemTooltip(m_ShowSearch ? "Close message search" : "Search messages");
  ImGui::SameLine();
  ImGui::SetNextItemWidth(-FLT_MIN);
  if (ImGui::BeginCombo("##Source", m_Source.empty() ? "All sources" : m_Source.c_str())) {
    if (ImGui::Selectable("All sources", m_Source.empty())) {
      m_Source.clear();
      changed = true;
    }
    for (const auto& source : m_Sources) {
      if (ImGui::Selectable(source.c_str(), m_Source == source)) {
        m_Source = source;
        changed = true;
      }
    }
    ImGui::EndCombo();
  }
  ImGui::TableNextColumn();
  constexpr char higherLabel[] = "Or higher";
  const auto& style = ImGui::GetStyle();
  const float toggleWidth =
      ImGui::GetFrameHeight() + style.ItemInnerSpacing.x + ImGui::CalcTextSize(higherLabel).x;
  ImGui::SetNextItemWidth(-toggleWidth - style.ItemSpacing.x);
  if (ImGui::BeginCombo("##Severity", m_Severity == AllSeverities ? "All severities"
                                                                  : SeverityLabel(m_Severity))) {
    for (int level = AllSeverities; level <= plog::verbose; ++level) {
      if (ImGui::Selectable(SeverityLabel(level), m_Severity == level)) {
        m_Severity = level;
        changed = true;
      }
    }
    ImGui::EndCombo();
  }
  ImGui::SameLine();
  ImGui::BeginDisabled(m_Severity <= plog::fatal);
  if (ImGui::Checkbox(higherLabel, &m_IncludeHigher)) {
    changed = true;
  }
  ImGui::EndDisabled();
  return changed;
}

bool LogPanel::RenderSearch() {
  const float clearWidth = ImGui::GetFrameHeight();
  ImGui::SetNextItemWidth(-clearWidth - ImGui::GetStyle().ItemSpacing.x);
  if (m_FocusSearch) {
    ImGui::SetKeyboardFocusHere();
    m_FocusSearch = false;
  }
  bool changed = ImGui::InputTextWithHint("##MessageQuery", "Search messages", m_SearchText,
                                          sizeof(m_SearchText));
  ImGui::SameLine();
  ImGui::BeginDisabled(m_SearchText[0] == '\0');
  if (ImGui::Button(ICON_MDI_CLOSE "##ClearSearch", ImVec2(clearWidth, clearWidth))) {
    m_SearchText[0] = '\0';
    m_FocusSearch = true;
    changed = true;
  }
  ImGui::SetItemTooltip("Clear search");
  ImGui::EndDisabled();
  return changed;
}

void LogPanel::RenderTable() {
  if (!ImGui::BeginTable(
          "LogRows", 4, ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable | ImGuiTableFlags_ScrollY,
          ImGui::GetContentRegionAvail())) {
    return;
  }
  ImGui::TableSetupScrollFreeze(0, 1);
  ImGui::TableSetupColumn("Time", ImGuiTableColumnFlags_WidthFixed, 100);
  ImGui::TableSetupColumn("Severity", ImGuiTableColumnFlags_WidthFixed, 75);
  ImGui::TableSetupColumn("Source", ImGuiTableColumnFlags_WidthFixed, 125);
  ImGui::TableSetupColumn("Message", ImGuiTableColumnFlags_WidthStretch);
  ImGui::TableHeadersRow();
  const int count = static_cast<int>(m_Visible.size());
  auto* selection = ImGui::BeginMultiSelect(ImGuiMultiSelectFlags_ClearOnEscape |
                                                ImGuiMultiSelectFlags_BoxSelect1d,
                                            m_Selection.Size, count);
  m_Selection.ApplyRequests(selection);
  for (size_t index = 0; index < m_Visible.size(); ++index) {
    const auto& row = m_Rows[m_Visible[index]];
    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(3);
    // Wrapped rows have variable heights. Cache their measurements even when off-screen.
    if (index == 0) {
      const float width = ImGui::GetContentRegionAvail().x;
      if (width != m_MessageWidth || m_FontSize != ImGui::GetFontSize()) {
        m_MessageWidth = width;
        m_FontSize = ImGui::GetFontSize();
        m_RowHeights.clear();
      }
    }
    if (index == m_RowHeights.size()) {
      const float height =
          ImGui::CalcTextSize(row.Message.c_str(), nullptr, false, m_MessageWidth).y;
      m_RowHeights.push_back(std::max(height, ImGui::GetTextLineHeight()));
    }
    const ImVec2 start = ImGui::GetCursorScreenPos();
    ImGui::PushID(index);
    ImGui::SetNextItemSelectionUserData(index);
    ImGui::Selectable("##Row", m_Selection.Contains(index), ImGuiSelectableFlags_SpanAllColumns,
                      ImVec2(0, m_RowHeights[index]));
    ImGui::PopID();
    if (ImGui::IsItemVisible()) {
      ImGui::SetCursorScreenPos(start);
      ImGui::PushTextWrapPos(0);
      ImGui::TextUnformatted(row.Message.c_str());
      ImGui::PopTextWrapPos();
      ImGui::TableSetColumnIndex(0);
      ImGui::TextUnformatted(row.Time.c_str());
      ImGui::TableSetColumnIndex(1);
      ImGui::TextUnformatted(SeverityLabel(row.Severity));
      ImGui::TableSetColumnIndex(2);
      ImGui::TextUnformatted(row.Source.c_str());
    }
  }
  m_Selection.ApplyRequests(ImGui::EndMultiSelect());
  if (m_Selection.Size > 0 && ImGui::Shortcut(ImGuiMod_Ctrl | ImGuiKey_C)) {
    ImGui::SetClipboardText(VisibleText(true).c_str());
  }
  ImGui::EndTable();
}

std::string LogPanel::VisibleText(bool selectedOnly) const {
  std::ostringstream text;
  for (size_t index = 0; index < m_Visible.size(); ++index) {
    if (selectedOnly && !m_Selection.Contains(static_cast<ImGuiID>(index))) {
      continue;
    }
    const auto& row = m_Rows[m_Visible[index]];
    text << row.Time << '\t' << SeverityLabel(row.Severity) << '\t' << row.Source << '\t'
         << row.Message << '\n';
  }
  return text.str();
}

} // namespace gits::gui
