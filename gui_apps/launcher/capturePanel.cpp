// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "capturePanel.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <thread>
#include <unordered_map>

#include "imGuiHelper.h"

#include "resource.h"
#include "launcherContext.h"
#include "baseContext.h"
#include "launcherActions.h"
#include "guiActions.h"
#include "fileActions.h"
#include "launcherLabels.h"
#include "captureActions.h"
#include "contextHelper.h"
#include "baseEventBus.h"

#include "mainWindow.h"

#include "configurationYAMLAuto.h"

namespace {
using namespace gits::gui;

#ifdef _WIN32
const std::vector<std::pair<const char*, Api>> apiMappings = {
    {Labels::API_NAME_SHORT_DX, Api::DIRECTX},
    {Labels::API_NAME_SHORT_GL, Api::OPENGL},
    {Labels::API_NAME_SHORT_VK, Api::VULKAN},
};
#else
const std::vector<std::pair<const char*, Api>> apiMappings = {
    {Labels::API_NAME_SHORT_GL, Api::OPENGL},
    {Labels::API_NAME_SHORT_VK, Api::VULKAN},
};
#endif

std::vector<const char*> GetApiNames() {
  std::vector<const char*> names;
  for (const auto& mapping : apiMappings) {
    names.push_back(mapping.first);
  }
  return names;
}

std::map<std::string, Api> GetApiMap() {
  std::map<std::string, Api> apiMap;
  for (const auto& mapping : apiMappings) {
    apiMap[mapping.first] = mapping.second;
  }
  return apiMap;
}

float WidthLastButton() {
  auto labels = {Labels::CHOOSE_TARGET, Labels::CLEAR_ARGUMENTS, Labels::CHOOSE_CAPTURE_CONFIG,
                 Labels::OPEN_CAPTURE_OUTPUT_PATH};

  float result = 0;
  for (const auto& label : labels) {
    auto width = gits::ImGuiHelper::WidthOf(gits::ImGuiHelper::Widgets::Button, label);
    if (width > result) {
      result = width;
    }
  }
  return result;
}

std::vector<std::string> SplitSteamLaunchArguments(const std::string& arguments) {
  std::vector<std::string> result;
  std::string current;
  bool quoted = false;
  char quoteCharacter = '\0';

  for (std::size_t i = 0; i < arguments.size(); ++i) {
    const char character = arguments[i];
    if (character == '"' || character == '\'') {
      if (quoted && character == quoteCharacter) {
        quoted = false;
        quoteCharacter = '\0';
      } else if (!quoted) {
        quoted = true;
        quoteCharacter = character;
      } else {
        current.push_back(character);
      }
    } else if (std::isspace(static_cast<unsigned char>(character)) && !quoted) {
      if (!current.empty()) {
        result.push_back(current);
        current.clear();
      }
    } else {
      current.push_back(character);
    }
  }

  if (!current.empty()) {
    result.push_back(current);
  }

  return result;
}
} // namespace

namespace gits::gui {
typedef LauncherContext::SideBarItem SideBarItem;

CapturePanel::CapturePanel() : BasePanel() {
  EventBus::GetInstance().subscribe<PathEvent>(
      std::bind(&CapturePanel::PathCallback, this, std::placeholders::_1));

  EventBus::GetInstance().subscribe<FileDropEvent>(
      std::bind(&CapturePanel::FileDropCallback, this, std::placeholders::_1));

  EventBus::GetInstance().subscribe<ContextEvent>(
      std::bind(&CapturePanel::ContextCallback, this, std::placeholders::_1));

  EventBus::GetInstance().subscribe<ActionEvent>(
      std::bind(&CapturePanel::ActionCallback, this, std::placeholders::_1));

  apiToolBar = std::make_unique<ImGuiHelper::TabGroup<Api>>(Labels::API_BUTTONS());
#ifdef _WIN32
  apiToolBar->SelectEntry(Api::DIRECTX);
#else
  apiToolBar->SelectEntry(Api::VULKAN);
#endif
}

void CapturePanel::Render() {
  RowTargetPath();
  RowArguments();
  RowCleanup();
  RowConfigPath();
  RowOutputPath();
  DroppedFilePath.reset();
}

void CapturePanel::RenderSimple() {
  RowTargetPath();
  RowArguments();
  RowOutputPath();
}

void CapturePanel::RowCleanup() {
  auto& context = LauncherContext::GetInstance();
  [[maybe_unused]] auto availableWidth = ImGui::GetContentRegionAvail().x;
  [[maybe_unused]] const auto style = ImGui::GetStyle();

  ImGui::Text(Labels::CLEANUP);

  ImGui::SameLine();
  ImGui::SetCursorPosX(context.TheMainWindow->WidthLeftColumn);
  ImGui::Checkbox(Labels::CLEAN_RECORDER_FILES, &CleanupOptions.CleanRecorderFiles);
  ImGuiHelper::AddTooltip(Labels::CLEAN_RECORDER_FILES_HINT);

  ImGui::SameLine();
  ImGui::Checkbox(Labels::CLEAN_RECORDER_CONFIG, &CleanupOptions.CleanRecorderConfig);
  ImGuiHelper::AddTooltip(Labels::CLEAN_RECORDER_CONFIG_HINT);

  ImGui::SameLine();
  ImGui::Checkbox(Labels::CLEAN_RECORDER_LOG, &CleanupOptions.CleanRecorderLog);
  ImGuiHelper::AddTooltip(Labels::CLEAN_RECORDER_LOG_HINT);

  ImGui::SameLine();
  if (ImGui::Button(Labels::FORCE_CLEANUP)) {
    gui::capture_actions::CleanupRecorderFiles(context.SelectedApiForCapture, CleanupOptions);
  }
  ImGuiHelper::AddTooltip(Labels::FORCE_CLEANUP_HINT);
}

const CaptureCleanupOptions CapturePanel::GetSelectedCleanupOptions() {
  return CleanupOptions;
}

void CapturePanel::RowTargetPath() {
  const auto style = ImGui::GetStyle();
  const std::vector<const char*> apis = GetApiNames();
  const std::map<std::string, Api> apiForString = GetApiMap();

  auto& context = LauncherContext::GetInstance();
  auto availableWidth = ImGui::GetContentRegionAvail().x;

  if (!this->SteamAppsLoaded) {
    this->SteamAppNames.clear();
    this->SteamAppDisplayNames.clear();

    auto steamInstallRoot = context.GetPathSafe(Path::STEAM_PATH, GitsAction::CAPTURE);
    if (steamInstallRoot.empty()) {
      steamInstallRoot = gui_actions::GetSteamInstallRoot();
      if (!steamInstallRoot.empty()) {
        context.SetPath(steamInstallRoot, Path::STEAM_PATH, GitsAction::CAPTURE, false);
      }
    }
    const auto steamApps = gui_actions::GetAvailableSteamApps(steamInstallRoot);
    this->SteamAppNames.reserve(steamApps.size() + 1);
    for (const auto& app : steamApps) {
      this->SteamAppNames.emplace_back(app.Name + " (" + app.AppId + ")");
    }

    if (this->SteamAppNames.empty()) {
      this->SteamAppNames.emplace_back(Labels::STEAM_APPS_EMPTY);
    }

    this->SteamAppDisplayNames.reserve(this->SteamAppNames.size());
    for (const auto& appName : this->SteamAppNames) {
      this->SteamAppDisplayNames.push_back(appName.c_str());
    }

    this->SteamAppsLoaded = true;
  }

  ImGui::Text(Labels::TARGET);

  ImGui::SameLine();
  ImGui::SetCursorPosX(context.TheMainWindow->WidthLeftColumn);

  ImGui::RadioButton(Labels::CAPTURE_TARGET_EXECUTABLE,
                     reinterpret_cast<int*>(&context.SelectedCaptureTargetType), 0);
  ImGui::SameLine();
  ImGui::RadioButton(Labels::CAPTURE_TARGET_STEAM_APP,
                     reinterpret_cast<int*>(&context.SelectedCaptureTargetType), 1);

  ImGui::SetCursorPosX(context.TheMainWindow->WidthLeftColumn);

  if (context.SelectedCaptureTargetType == CaptureTargetType::EXECUTABLE) {
    auto allocatedWidth = availableWidth - ImGui::GetCursorPosX() - WidthLastButton();
    context_helper::PathInput("###InputPath", Path::CAPTURE_TARGET, GitsAction::CAPTURE, 0,
                              allocatedWidth);
    ImGuiHelper::AddTooltip(Labels::TARGET_INPUT_HINT);

    if (DroppedFilePath.has_value() &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
      context.SetPath(DroppedFilePath.value(), Path::CAPTURE_TARGET, GitsAction::CAPTURE);
      DroppedFilePath.reset();
    }

    ImGui::SameLine();
    ImGui::SetNextItemWidth(WidthLastButton());
    if (ImGui::Button(Labels::CHOOSE_TARGET, ImVec2(WidthLastButton(), 0))) {
      gui_actions::ShowFileDialog(FileDialogKey{Path::CAPTURE_TARGET, GitsAction::CAPTURE});
    }
    ImGuiHelper::AddTooltip(Labels::CHOOSE_TARGET_HINT);
  } else {
    float longestSteamLabelWidth = 0.0f;
    for (const auto& appName : this->SteamAppNames) {
      longestSteamLabelWidth =
          std::max(longestSteamLabelWidth, ImGui::CalcTextSize(appName.c_str()).x);
    }

    const float availableSteamComboWidth =
        std::max(0.0f, availableWidth - context.TheMainWindow->WidthLeftColumn);
    const float steamComboWidth =
        std::min(availableSteamComboWidth,
                 std::max(longestSteamLabelWidth + style.FramePadding.x * 2.0f + 32.0f, 180.0f));

    ImGui::SetNextItemWidth(steamComboWidth);
    ImGui::Combo("###SteamAppSelection", &this->SelectedSteamAppIndex,
                 this->SteamAppDisplayNames.data(),
                 static_cast<int>(this->SteamAppDisplayNames.size()));
    ImGuiHelper::AddTooltip(Labels::STEAM_APP_SELECTION_HINT);

    ImGui::Text(Labels::STEAM_ROOT);
    ImGui::SameLine();
    ImGui::SetCursorPosX(context.TheMainWindow->WidthLeftColumn);
    const auto steamPathWidth =
        std::max(180.0f, availableWidth - ImGui::GetCursorPosX() - WidthLastButton());
    context_helper::PathInput("###SteamRootPathInput", Path::STEAM_PATH, GitsAction::CAPTURE, 0,
                              steamPathWidth);
    ImGui::SameLine();
    if (ImGui::Button(Labels::CHOOSE_STEAM_ROOT, ImVec2(WidthLastButton(), 0))) {
      gui_actions::ShowFileDialog(FileDialogKey{Path::STEAM_PATH, GitsAction::CAPTURE});
    }
    ImGuiHelper::AddTooltip(Labels::STEAM_ROOT_HINT);
  }

  // Steam app capture is supported for Vulkan only for now
  const bool steamTarget = context.SelectedCaptureTargetType == CaptureTargetType::STEAM_APP;
  for (const auto& [api, item] : Labels::API_BUTTONS()) {
    apiToolBar->SetVisible(api, !steamTarget || api == Api::VULKAN);
  }
  if (steamTarget && context.SelectedApiForCapture != Api::VULKAN) {
    apiToolBar->SelectEntry(Api::VULKAN);
    context.SetCaptureAPI(Api::VULKAN);
  }

  ImGui::Text(Labels::API_LABEL);
  ImGui::SameLine();
  ImGui::SetCursorPosX(context.TheMainWindow->WidthLeftColumn);
  if (apiToolBar->Render(true)) {
    // Update the selected API in context when user changes selection
    // is the current path based on the BASE path + API?
    // ==> change it.
    // otherwise: leave it as is, user is explicitly selecting an API for capture that might be different than the one in the config file
    context.SetCaptureAPI(apiToolBar->Selected());
  }
}

void CapturePanel::RowArguments() {
  auto& context = LauncherContext::GetInstance();
  auto availableWidth = ImGui::GetContentRegionAvail().x;
  ImGui::Text(Labels::CUSTOM_ARGS);
  ImGui::SameLine();
  ImGui::SetCursorPosX(context.TheMainWindow->WidthLeftColumn);

  auto remainingWidth = availableWidth - ImGui::GetCursorPosX() - WidthLastButton();
  if (ImGuiHelper::InputString("###CustomArgumentsInput", context.CaptureCustomArguments, 0,
                               remainingWidth)) {
    // nothing
  }
  ImGuiHelper::AddTooltip(Labels::CUSTOM_ARGS_INPUT_HINT);

  ImGui::SameLine();
  if (ImGui::Button(Labels::CLEAR_ARGUMENTS, ImVec2(WidthLastButton(), 0))) {
    context.CaptureCustomArguments.clear();
  }
  ImGuiHelper::AddTooltip(Labels::CLEAR_ARGUMENTS_HINT);
}

void CapturePanel::RowConfigPath() {
  auto& context = LauncherContext::GetInstance();
  auto availableWidth = ImGui::GetContentRegionAvail().x;
  ImGui::Text(Labels::CAPTURE_CONFIG);
  ImGui::SameLine();
  ImGui::SetCursorPosX(context.TheMainWindow->WidthLeftColumn);

  auto remainingWidth = availableWidth - ImGui::GetCursorPosX();
  auto allocatedWidth = remainingWidth - WidthLastButton();

  context_helper::PathInput("###ConfigPathInput", Path::CONFIG, GitsAction::CAPTURE, 0,
                            allocatedWidth);
  ImGuiHelper::AddTooltip(Labels::CAPTURE_CONFIG_INPUT_HINT);

  if (DroppedFilePath.has_value() &&
      ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenBlockedByActiveItem)) {
    context.SetPath(DroppedFilePath.value(), Path::CONFIG, GitsAction::CAPTURE);
    DroppedFilePath.reset();
  }

  ImGui::SameLine();
  ImGui::SetNextItemWidth(WidthLastButton());
  if (ImGui::Button(Labels::CHOOSE_CAPTURE_CONFIG, ImVec2(WidthLastButton(), 0))) {
    gui_actions::ShowFileDialog(FileDialogKey{Path::CONFIG, GitsAction::CAPTURE});
  }
  ImGuiHelper::AddTooltip(Labels::CHOOSE_CAPTURE_CONFIG_HINT);
}

void CapturePanel::RowOutputPath() {
  auto& context = LauncherContext::GetInstance();
  auto availableWidth = ImGui::GetContentRegionAvail().x;
  ImGui::Text(Labels::CAPTURE_OUTPUT_PATH);
  ImGui::SameLine();
  ImGui::SetCursorPosX(context.TheMainWindow->WidthLeftColumn);

  auto remainingWidth = availableWidth - ImGui::GetCursorPosX();
  auto allocatedWidth =
      remainingWidth -
      ImGuiHelper::WidthOf(ImGuiHelper::Widgets::Button, Labels::CHOOSE_CAPTURE_OUTPUT_PATH) -
      WidthLastButton() - 8;

  context_helper::PathInput("###OutputPathInput", Path::OUTPUT_STREAM, GitsAction::CAPTURE, 0,
                            allocatedWidth);
  ImGuiHelper::AddTooltip(Labels::CAPTURE_OUTPUT_PATH_INPUT_HINT);

  ImGui::SameLine();
  if (ImGui::Button(Labels::CHOOSE_CAPTURE_OUTPUT_PATH)) {
    gui_actions::ShowFileDialog(FileDialogKey{Path::OUTPUT_STREAM, GitsAction::CAPTURE});
  }
  ImGuiHelper::AddTooltip(Labels::CHOOSE_CAPTURE_OUTPUT_PATH_HINT);
#ifdef _WIN32
  ImGui::SameLine();
  ImGui::SetNextItemWidth(WidthLastButton());
  if (ImGui::Button(Labels::OPEN_CAPTURE_OUTPUT_PATH, ImVec2(WidthLastButton(), 0))) {
    const auto outputStreamPath = context.GetPathSafe(Path::OUTPUT_STREAM, GitsAction::CAPTURE);
    gui_actions::OpenFolder(outputStreamPath);
  }
  ImGuiHelper::AddTooltip(Labels::OPEN_CAPTURE_OUTPUT_PATH_HINT);
#endif
}

void CapturePanel::CaptureStream() {
  auto& context = LauncherContext::GetInstance();
  const auto status = context.SetStatusMessage("Capturing stream...");
  const auto preparationFailed = [&context, status] {
    context.AppendStatusMessage(status, "setup failed. See the application log.");
    EventBus::GetInstance().publish(ActionEvent::Type::CaptureSetup, ActionEvent::State::Ended,
                                    ActionEvent::Result::RESULT_FAILURE);
  };
  // The capture starts once the target is launched.
  const auto publishSetupSucceeded = [&context] {
    context.CaptureInQuietPeriod = false;
    context.CaptureMonitoredPid = 0;
    context.CaptureQuietPeriodStartTick = 0;
    EventBus::GetInstance().publish(ActionEvent::Type::CaptureSetup, ActionEvent::State::Ended,
                                    ActionEvent::Result::RESULT_SUCCESS);
    EventBus::GetInstance().publish(ActionEvent::Type::Capture, ActionEvent::State::Started,
                                    ActionEvent::Result::RESULT_UNKNOWN);
  };

  context.SetGITSLogText("");

  const std::map<Api, std::string> stringForApi = {{Api::UNKNOWN, Labels::NOT_AVAILABLE},
                                                   {Api::DIRECTX, Labels::API_NAME_SHORT_DX},
                                                   {Api::OPENGL, Labels::API_NAME_SHORT_GL},
                                                   {Api::VULKAN, Labels::API_NAME_SHORT_VK}};

  const bool steamCapture = context.SelectedCaptureTargetType == CaptureTargetType::STEAM_APP;
  std::filesystem::path executablePath = context.GetPathSafe(Path::CAPTURE_TARGET);
  std::string steamAppId;

  context.CaptureSteamAppTarget = steamCapture;
  EventBus::GetInstance().publish(ActionEvent::Type::CaptureSetup, ActionEvent::State::Started,
                                  ActionEvent::Result::RESULT_UNKNOWN);

  if (steamCapture) {
    if (this->SelectedSteamAppIndex < 0 ||
        this->SelectedSteamAppIndex >= static_cast<int>(this->SteamAppNames.size()) ||
        this->SteamAppNames.empty() || this->SteamAppNames.front() == Labels::STEAM_APPS_EMPTY) {
      LOG_ERROR << "No Steam app was selected for capture";
      preparationFailed();
      return;
    }

    const auto& selectedText = this->SteamAppNames[this->SelectedSteamAppIndex];
    const auto appIdStart = selectedText.rfind(" (");
    const auto appIdEnd = selectedText.rfind(')');
    if (appIdStart == std::string::npos || appIdEnd == std::string::npos ||
        appIdEnd <= appIdStart + 2) {
      LOG_ERROR << "Selected Steam app did not contain a usable app ID: " << selectedText;
      preparationFailed();
      return;
    }
    steamAppId = selectedText.substr(appIdStart + 2, appIdEnd - appIdStart - 2);
  } else if (executablePath.empty()) {
    LOG_ERROR << "No target application was selected for capture";
    preparationFailed();

    return;
  }

  const auto gitsBasePath = context.GetPathSafe(Path::GITS_BASE);
  if (gitsBasePath.empty()) {
    LOG_ERROR << "No GITS base path for capture was selected";
    preparationFailed();

    return;
  }

  std::filesystem::path captureConfigPath = context.GetPathSafe(Path::CONFIG, GitsAction::CAPTURE);
  if (captureConfigPath.empty()) {
    LOG_ERROR << "No config for capture was selected";
    preparationFailed();

    return;
  }

  if (!FileActions::Exists(gitsBasePath)) {
    LOG_ERROR << "Selected GITS base path for capture: " << gitsBasePath.string()
              << " doesn't exist";
    preparationFailed();

    return;
  }

  if (context.SelectedApiForCapture == Api::UNKNOWN) {
    LOG_ERROR << "No API was selected for capture";
    preparationFailed();

    return;
  }

  std::unordered_map<std::string, std::string> environmentOverrides;
#ifdef _WIN32
  if (!steamCapture) {
    LOG_INFO << "Copying recorder files for capture for API: "
             << stringForApi.at(context.SelectedApiForCapture);
    if (!capture_actions::CopyRecorderFiles(gitsBasePath, executablePath.parent_path(),
                                            context.SelectedApiForCapture)) {
      preparationFailed();

      return;
    }
  }
#else
  const auto recorderDirectoryName =
      capture_actions::GetRecorderDirectoryNameForApi(context.SelectedApiForCapture);
  const auto recorderDirectory =
      gitsBasePath / filesystem_names::RECORDER_DIRECTORY_NAME / recorderDirectoryName;
  if (recorderDirectoryName.empty() || !FileActions::Exists(recorderDirectory)) {
    LOG_ERROR << "Recorder directory for selected API: " << recorderDirectory.string()
              << " doesn't exist";
    preparationFailed();

    return;
  }

  if (!steamCapture) {
    std::string libraryPath = recorderDirectory.string();
    const char* currentLibraryPath = std::getenv(steam_names::LD_LIBRARY_PATH_ENVIRONMENT);
    if (currentLibraryPath != nullptr && currentLibraryPath[0] != '\0') {
      libraryPath += ":" + std::string(currentLibraryPath);
    }
    environmentOverrides.emplace(steam_names::LD_LIBRARY_PATH_ENVIRONMENT, std::move(libraryPath));
    LOG_INFO << "Using recorder directory via LD_LIBRARY_PATH for API: "
             << stringForApi.at(context.SelectedApiForCapture);
  }
#endif

  const auto temporaryConfigDirectory =
      steamCapture ? gitsBasePath / filesystem_names::RECORDER_DIRECTORY_NAME /
                         steam_names::VULKAN_LAYER_DIRECTORY
                   :
#ifdef _WIN32
                   executablePath.parent_path()
#else
                   recorderDirectory
#endif
      ;
  TmpConfigInfo = PrepareTemporaryConfigFile(GitsAction::CAPTURE, temporaryConfigDirectory);

  if (TmpConfigInfo.TemporaryConfigPath.empty()) {
    LOG_ERROR << "Couldn't capture the stream. Couldn't create a temporary config file";
    preparationFailed();

    return;
  }

  if (steamCapture) {
#ifdef _WIN32
    const auto steamInstallRoot = context.GetPathSafe(Path::STEAM_PATH, GitsAction::CAPTURE);
    const std::filesystem::path steamExecutable = steamInstallRoot / "steam.exe";
#else
    const std::filesystem::path steamExecutable = steam_names::EXECUTABLE;
#endif
    const auto vkLayerPath = gitsBasePath / filesystem_names::RECORDER_DIRECTORY_NAME /
                             steam_names::VULKAN_LAYER_DIRECTORY;
    auto steamEnvironmentOverrides = environmentOverrides;
    steamEnvironmentOverrides[steam_names::VK_LAYER_PATH_ENVIRONMENT] = vkLayerPath.string();
    steamEnvironmentOverrides[steam_names::VK_INSTANCE_LAYERS_ENVIRONMENT] =
        steam_names::VK_INSTANCE_LAYERS_VALUE;

    std::vector<std::string> steamArgs = {steam_names::APPLAUNCH_ARGUMENT, steamAppId};
    const auto customSteamLaunchArguments =
        SplitSteamLaunchArguments(context.CaptureCustomArguments);
    steamArgs.insert(steamArgs.end(), customSteamLaunchArguments.begin(),
                     customSteamLaunchArguments.end());

    std::thread([&context, steamExecutable, steamArgs, steamEnvironmentOverrides, preparationFailed,
                 publishSetupSucceeded]() {
      if (!context.SteamRelaunchedWithEnvironment.load()) {
        if (gui_actions::IsSteamProcessRunning()) {
          LOG_INFO << "Steam is already running; shutting it down before relaunch with GITS env "
                      "vars";
#ifdef _WIN32
          // Let Steam shut itself down so its helper processes exit too. A hard kill is only the
          // fallback.
          FileActions::LaunchExecutable(steamExecutable, {"-shutdown"}, true);
          if (gui_actions::WaitForSteamToExit(std::chrono::seconds(30))) {
            LOG_INFO << "Steam shut down gracefully";
          } else {
            LOG_WARNING << "Steam did not shut down gracefully; terminating it";
            gui_actions::TerminateSteamProcess();
          }
#else
          if (!gui_actions::TerminateSteamProcess()) {
            LOG_ERROR << "Failed to terminate Steam before relaunch; game launch aborted";
            preparationFailed();
            return;
          }
#endif
          if (!gui_actions::WaitForSteamToExit(std::chrono::seconds(10))) {
            LOG_ERROR << "Steam did not exit before relaunch; game launch aborted";
            preparationFailed();
            return;
          }
        }
      }

      // Steam's app-launch flow exits as soon as the Steam client acknowledges the request.
      // The actual game lifetime is not the lifetime of the steam process, so do not wait for it or
      // trigger the capture-end logic here. Finalize capture remains user-driven.
      FileActions::LaunchExecutableAsync(steamExecutable, steamArgs, std::filesystem::path(),
                                         nullptr, steamEnvironmentOverrides);
      context.SteamRelaunchedWithEnvironment = true;
      publishSetupSucceeded();
    }).detach();

    return;
  }

  publishSetupSucceeded();
  FileActions::LaunchExecutableThreadCallbackOnExit(
      executablePath, context.CLIArguments, executablePath.parent_path(), nullptr, nullptr,
      [&context](uint32_t pid) {
        context.CaptureMonitoredPid = pid;
        context.CaptureInQuietPeriod = false;
        context.CaptureQuietPeriodStartTick = 0;
      },
      [executablePath, status](bool success) {
        capture_actions::StartPostExitMonitoring(executablePath, status, success);
      },
      environmentOverrides);
}

void CapturePanel::PathCallback(const Event& e) {
  const PathEvent& pathEvent = static_cast<const PathEvent&>(e);

  if (!pathEvent.Mode.has_value() || pathEvent.Mode.value() != GitsAction::CAPTURE) {
    return;
  }

  switch (pathEvent.EventType) {
  case PathEvent::Type::CONFIG:
    gui_actions::LoadConfigFile(GitsAction::CAPTURE);
    break;
  case PathEvent::Type::STEAM_PATH:
    this->SteamAppsLoaded = false;
    this->SelectedSteamAppIndex = 0;
    break;
  default:
    break;
  }
}

void CapturePanel::FileDropCallback(const Event& e) {
  auto& baseContext = BaseContext::GetBaseInstance();
  const FileDropEvent& fileDropEvent = static_cast<const FileDropEvent&>(e);
  if (baseContext.SelectedAction == GitsAction::CAPTURE) {
    DroppedFilePath = fileDropEvent.FilePath;
  }
}

void CapturePanel::ContextCallback(const Event& e) {
  const ContextEvent& contextEvent = static_cast<const ContextEvent&>(e);

  auto& context = LauncherContext::GetInstance();
  auto& configurationForMode = context.ConfigurationForAction(GitsAction::CAPTURE);

  if (contextEvent.EventType == ContextEvent::Type::InMemoryConfigurationChanged) {
    configurationForMode.ConfigurationDirty = true;
  }
}

void CapturePanel::ActionCallback(const Event& e) {
  const ActionEvent& actionEvent = static_cast<const ActionEvent&>(e);

  if (actionEvent.EventType == ActionEvent::Type::Capture &&
      actionEvent.ActionState == ActionEvent::State::Ended) {
    gui_actions::RestoreOriginalConfigIfNeeded(TmpConfigInfo);
    TmpConfigInfo = TemporaryConfigInfo();
    auto& context = LauncherContext::GetInstance();
    context.CaptureSteamAppTarget = false;
  }

  if (actionEvent.EventType == ActionEvent::Type::CaptureSetup &&
      actionEvent.ActionState == ActionEvent::State::Ended &&
      actionEvent.ActionResult == ActionEvent::Result::RESULT_FAILURE) {
    // The setup can fail before the temporary config was created.
    if (!TmpConfigInfo.TemporaryConfigPath.empty()) {
      gui_actions::RestoreOriginalConfigIfNeeded(TmpConfigInfo);
    }
    TmpConfigInfo = TemporaryConfigInfo();
    LauncherContext::GetInstance().CaptureSteamAppTarget = false;
  }
}
} // namespace gits::gui
