// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "launcherApp.h"

#include "resource.h"
#include "launcherLabels.h"
#include "imGuiHelper.h"
#include "launcherContext.h"
#include "guiActions.h"

namespace gits::gui {

LauncherConfig* LauncherApp::InitializeApp() {
  auto& context = LauncherContext::GetInstance();

  m_LauncherConfig = new LauncherConfig();
  m_LauncherConfig->FillFromFile();
  context.LauncherConfiguration = m_LauncherConfig;
  context.CurrentMode = m_LauncherConfig->LastMode;

  return m_LauncherConfig;
};

void LauncherApp::CreateUI() {
  auto& context = LauncherContext::GetInstance();

  gui_actions::DetectBasePaths();

  SetAllConfigsFromBasePath();

#ifdef _WIN32
  LOG_INFO << Labels::LOG_LAUNCHER_ADMIN_MODE_PREFIX
           << (context.IsAdminMode ? Labels::LOG_LAUNCHER_ADMIN_MODE_YES
                                   : Labels::LOG_LAUNCHER_ADMIN_MODE_NO);
#endif

  context.BtnsSideBar = new ImGuiHelper::TabGroup<LauncherContext::SideBarItem>(Labels::SIDE_BAR(),
                                                                                false, true, true);

  context.TheMainWindow = std::make_shared<MainWindow>(m_LogPanel);
  mainWindow = context.TheMainWindow;

  // Initialize panels and UI in the desired startup state
  context.ChangeMode(GitsAction::CAPTURE);
  context.SetCaptureAPI(context.SelectedApiForCapture);

  context.SendAllPathsSetEvents();

  gui_actions::LoadConfigFile(context.SelectedAction);
};

void LauncherApp::RenderUI() {
  auto& context = LauncherContext::GetInstance();

  const auto& io = ImGui::GetIO();
  ImGui::SetNextWindowPos(ImVec2(0.0f, 0.0f));
  ImGui::SetNextWindowSize(io.DisplaySize);

  ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 4.0f);
  ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));

  ImGui::Begin("Full Window", nullptr,
               ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_AlwaysAutoResize);
  ImGui::PopStyleVar();

  ImGui::BeginChild("LauncherContent", ImVec2(0.0f, -StatusBar::GetHeight()),
                    ImGuiChildFlags_AlwaysUseWindowPadding, ImGuiWindowFlags_MenuBar);
  try {
    mainWindow->Render();
    gui_actions::FileDialogs();
  } catch (const std::exception& e) {
    ImGui::Text("UI Rendering Error: %s", e.what());
  }
  ImGui::EndChild();
  m_StatusBar.Render();

  if (context.UIScaleDelta.has_value()) {
    m_UpdateUIScale = context.UIScaleDelta;
    context.UIScaleDelta = std::nullopt;
  }
  m_ShouldQuit = context.ShouldQuit;

  ImGui::End();
  ImGui::PopStyleVar();
};

void LauncherApp::DestroyUI() {
  auto& context = LauncherContext::GetInstance();

  delete context.BtnsSideBar;
  context.BtnsSideBar = nullptr;
  mainWindow.reset();
};

void LauncherApp::OnFileDrop(const std::filesystem::path& filePath) {
  gits::gui::FileDropEvent event{std::filesystem::path(filePath)};
  gits::gui::EventBus::GetInstance().publish(event);
}
} // namespace gits::gui
