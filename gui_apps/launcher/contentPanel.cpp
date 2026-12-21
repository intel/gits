// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "contentPanel.h"

#include "launcherContext.h"
#include "baseContext.h"
#include "launcherActions.h"
#include "launcherLabels.h"
#include "captureActions.h"
#include "mainWindow.h"
#include "baseEventBus.h"
#include "contextHelper.h"
#include "streamFile.h"

namespace gits::gui {

typedef LauncherContext::SideBarItem SideBarItem;

ContentPanel::ContentPanel(BasePanel& logPanel) : m_LogPanel(logPanel) {

  EventBus::GetInstance().subscribe<ActionEvent>(
      std::bind(&ContentPanel::CaptureActionCallback, this, std::placeholders::_1),
      {ActionEvent::Type::CaptureSetup, ActionEvent::Type::Capture});
}

ContentPanel::~ContentPanel() {
  // nothing
}

float ContentPanel::WidthColumn1(bool resetSize) {
  static float cached_width = -1.0;
  if (cached_width < 0 || resetSize) {
    const std::vector<std::string> row_labels = {Labels::STREAM,
                                                 Labels::TARGET,
                                                 Labels::CLEANUP,
                                                 Labels::PLAYER_PATH,
                                                 Labels::BASE_PATH,
                                                 Labels::CONFIG,
                                                 Labels::CAPTURE_CONFIG,
                                                 Labels::CUSTOM_ARGS,
                                                 Labels::CAPTURE_CUSTOM_ARGS,
                                                 Labels::CAPTURE_OUTPUT_PATH};
    float maxWidth = Labels::MaxLength(row_labels);
    maxWidth = std::max(maxWidth, Labels::MaxLength(Labels::SIDE_BAR_VEC()));
    cached_width = maxWidth + 8 + 24;
  }
  return cached_width;
}

void ContentPanel::Render() {
  auto& context = LauncherContext::GetInstance();
  if (ImGui::BeginTable("MainLayoutTable", 2, ImGuiTableFlags_BordersInnerV)) {
    ImGui::TableSetupColumn("Sidebar", ImGuiTableColumnFlags_WidthFixed, WidthColumn1() - 12.0f);
    ImGui::TableSetupColumn("Content", ImGuiTableColumnFlags_WidthStretch);

    ImGui::TableNextRow();
    ImGui::TableSetColumnIndex(0);

    context.BtnsSideBar->Render(true);

    ImGui::TableSetColumnIndex(1);
    bool renderDummy = false;
    auto area = ImGui::GetContentRegionAvail();
    if (context.BtnsSideBar->HasSelection()) {
      switch (context.BtnsSideBar->Selected()) {
      case SideBarItem::YAML_CONFIG:
        ImGui::BeginChild("yamlPanel", ImVec2(area.x, area.y), true);
        m_YAMLPanel.Render();
        ImGui::EndChild();
        break;
      case SideBarItem::LOG:
        ImGui::BeginChild("gitsLogArea", ImVec2(area.x, area.y), true);
        m_LogPanel.Render();
        ImGui::EndChild();
        break;
      case SideBarItem::STATS:
        ImGui::BeginChild("StatsArea", ImVec2(area.x, area.y), true);
        m_MetaDataPanel.Render();
        ImGui::EndChild();
        break;
      case SideBarItem::OPTIONS:
        ImGui::BeginChild("OptionsPanel", ImVec2(area.x, area.y), true);
        m_OptionsPanel.Render();
        ImGui::EndChild();
        break;
      case SideBarItem::RESOURCE_DUMP:
        ImGui::BeginChild("Resource dump", ImVec2(area.x, area.y), true);
        m_ResourceDumpPanel.Render();
        ImGui::EndChild();
        break;
      default:
        renderDummy = true;
        break;
      }
    }
    if (renderDummy) {
      ImGui::BeginChild("ContentArea", ImVec2(area.x, area.y), true);
      ImGui::Text(gits::gui::Labels::NOT_IMPLEMENTED_YET);
      ImGui::EndChild();
    }
    ImGui::EndTable();
  }
}

void ContentPanel::RenderSimple() {
  m_OptionsPanel.RenderSimple();

  ImVec2 logAreaSize = ImGui::GetContentRegionAvail();
  ImGui::BeginChild("ExecutionLogSimple", logAreaSize, true);
  m_LogPanel.Render();
  ImGui::EndChild();
}

void ContentPanel::CaptureActionCallback(const Event& e) {
  const ActionEvent& actionEvent = static_cast<const ActionEvent&>(e);

  auto& context = LauncherContext::GetInstance();
  auto& baseContext = BaseContext::GetBaseInstance();

  if (actionEvent.EventType == ActionEvent::Type::CaptureSetup) {
    if (actionEvent.ActionState == ActionEvent::State::Ended &&
        actionEvent.ActionResult == ActionEvent::Result::RESULT_FAILURE) {
      // Some recorder files might have been copied already. The target never ran, so there is no
      // capture log to show or clean up.
      auto cleanupOptions = context.TheMainWindow->GetCleanupOptions();
      cleanupOptions.CleanRecorderLog = false;
      capture_actions::CleanupRecorderFiles(baseContext.SelectedApiForCapture, cleanupOptions);
    }
    return;
  }

  switch (actionEvent.ActionState) {
  case ActionEvent::State::Started: {
    baseContext.SetGITSLogText("");
    break;
  }
  case ActionEvent::State::Ended: {
    auto logPath =
        capture_actions::FindLatestRecorderLog(capture_actions::GetRecorderLogDirectory());

    if (logPath.empty()) {
      context.BtnsSideBar->SelectEntry(LauncherContext::SideBarItem::LOG);
      return;
    }

    std::ifstream file(logPath);
    if (!file.is_open()) {
      context.BtnsSideBar->SelectEntry(LauncherContext::SideBarItem::LOG);
      return;
    }
    std::string content((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
    file.close();
    baseContext.AddGITSLogText(content);
    std::istringstream lines(content);
    const auto source = baseContext.GetPathSafe(Path::CAPTURE_TARGET).filename().string();
    for (std::string line; std::getline(lines, line);) {
      baseContext.AddExternalLogLine(source, std::move(line));
    }
    context.BtnsSideBar->SelectEntry(LauncherContext::SideBarItem::LOG);

    const auto& streamDirectory = capture_actions::GetStreamDirectoryFromLog(content);
    if (streamDirectory.has_value()) {
      auto streamPath = StreamFileInDirectory(streamDirectory.value());
      baseContext.SetPath(streamPath, Path::INPUT_STREAM, GitsAction::PLAYBACK);
      baseContext.SetPath(std::move(streamPath), Path::INPUT_STREAM, GitsAction::SUBCAPTURE);
    }

    capture_actions::CleanupRecorderFiles(baseContext.SelectedApiForCapture,
                                          context.TheMainWindow->GetCleanupOptions());
    break;
  }
  default:
    break;
  }
}

} // namespace gits::gui
