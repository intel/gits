// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "imgui.h"
#include <filesystem>
#include <functional>
#include <fstream>
#include <utility>
#include <optional>
#include <memory>
#include <mutex>
#include <cstdint>
#include <iostream>
#include <atomic>
#include <string>
#include <yaml-cpp/yaml.h>

#ifdef _WIN32
#include <windows.h>
#endif

#include "configurationAuto.h"

#include "appPaths.h"
#include "baseCommon.h"
#include "basePanel.h"
#include "metaDataActions.h"
#include "imGuiHelper.h"
#include "textEditorWidget.h"
#include "uiLog.h"

#include "baseConfig.h"
#include "log.h"

namespace gits::gui {

typedef gits::ImGuiHelper::TextEditorWidget TextEditorWidget;

class MainWindow;

class BaseContext {
public:
  static BaseContext& GetBaseInstance();
  // Every binary has its own instance pointer; a Studio module points its copy at Studio's
  // context before it creates its panel.
  static void SetBaseInstance(BaseContext& context);

  struct GitsActionConfiguration {
    bool ConfigurationDirty = false;
    std::string BaseGitsConfigurationStr; // This preserves the comments
    std::string ModifiedGitsConfigurationStr;
    std::string ConfigDeltaStr;
    Configuration BaseGitsConfiguration;
    Configuration ModifiedGitsConfiguration;
    YAML::Node BaseOverrides;
    YAML::Node ModifiedOverrides;
    STREAM_META_DATA MetaData; // Only relevant for Playback and Subcapture modes

    GitsActionConfiguration(bool& baseConfigValidityFlag, bool& modifiedConfigValidityFlag)
        : ConfigurationDirty(false),
          BaseGitsConfigurationStr(""),
          ModifiedGitsConfigurationStr(""),
          ConfigDeltaStr(""),
          BaseGitsConfiguration(baseConfigValidityFlag),
          ModifiedGitsConfiguration(modifiedConfigValidityFlag),
          BaseOverrides(),
          ModifiedOverrides(),
          MetaData() {}
  };

  GitsActionConfiguration CaptureGitsConfig;
  GitsActionConfiguration PlaybackGitsConfig;
  GitsActionConfiguration SubcaptureGitsConfig;

  std::optional<FileDialogKey> CurrentFileDialogKey = std::nullopt;
  std::optional<float> UIScaleDelta = std::nullopt;

  bool ShouldQuit = false;
  virtual BaseConfig* GetBaseConfiguration();

  std::optional<std::filesystem::path> GetPath(
      Path pathType, std::optional<GitsAction> gitsAction = std::nullopt) const;
  std::filesystem::path GetPathSafe(Path pathType,
                                    std::optional<GitsAction> gitsAction = std::nullopt) const;
  bool SetPath(std::filesystem::path path,
               Path pathType,
               std::optional<GitsAction> gitsAction = std::nullopt,
               bool sendEvent = true);

  std::filesystem::path GetGITSPlayerPath() const;
  std::filesystem::path GetRecorderConfigPathForApi(Api api) const;
  std::filesystem::path GetPlayerConfigPath() const;

  bool DetectBasePaths();
  void ResetBasePaths();

  void SetGITSLogText(std::string text);
  std::string GetGITSLogText() const;
  void AddGITSLogText(std::string msg);
  void AddExternalLogLine(const std::string& source, std::string line);
  plog::IAppender* ModuleLogAppender(std::string source);
  bool SaveLogToFile(const std::filesystem::path& filePath) const;

  using StatusId = std::uint64_t;
  // Virtual, so that a Studio module's call runs the code of the binary that created the
  // context: every binary has its own C++ runtime, and the message belongs to that binary.
  virtual StatusId SetStatusMessage(const std::string& message, const std::string& source = {});
  virtual void AppendStatusMessage(StatusId id, const std::string& outcome);
  std::string GetStatusMessage() const;
  virtual void ClearStatusMessage();

  std::vector<UiLogEntry> DrainLogEntries();
  void ExportLog(std::string text);

  void SendAllPathsSetEvents();

  GitsActionConfiguration& ConfigurationForAction(std::optional<GitsAction> action = std::nullopt);
  void UpdateInMemoryConfig(std::optional<GitsAction> action = std::nullopt);

  GitsAction SelectedAction = GitsAction::PLAYBACK;
#ifdef _WIN32
  Api SelectedApiForCapture = Api::DIRECTX;
#else
  Api SelectedApiForCapture = Api::VULKAN;
#endif
  CaptureTargetType SelectedCaptureTargetType = CaptureTargetType::EXECUTABLE;
  Api GetStreamAPI();

  void SetCaptureAPI(Api api);

  const AppPaths& GetAppPaths() const;
  void SetAppPaths(const AppPaths& paths);

  std::vector<std::string> CLIArguments;
  std::atomic<bool> SubcaptureInProgress = false;
  std::atomic<uint32_t> CaptureMonitoredPid = 0;
  std::atomic<bool> CaptureInQuietPeriod = false;
  std::atomic<bool> CaptureSteamAppTarget = false;
  std::atomic<bool> SteamRelaunchedWithEnvironment = false;
  std::atomic<std::chrono::steady_clock::duration::rep> CaptureQuietPeriodStartTick = 0;

protected:
  explicit BaseContext(std::string appName = "GITS");

private:
  static BaseContext* Instance;

  UiLogQueue m_LogQueue;
  std::vector<std::shared_ptr<plog::IAppender>> m_LogAppenders;
  std::string m_ExportText;
  mutable std::mutex m_RunLogMutex;
  std::string m_RunLog;

  void UpdateConfigDelta(std::optional<GitsAction> action = std::nullopt);

  AppPaths Paths;
  mutable std::mutex StatusMutex;
  StatusId StatusGeneration = 0;
  std::string StatusMessage;
};
} // namespace gits::gui
