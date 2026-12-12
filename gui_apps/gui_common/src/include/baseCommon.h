// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <filesystem>
#include <string>

namespace gits::gui {

namespace filesystem_names {
static constexpr const char* RECORDER_CONFIG_FILENAME = "gits_config.yml";
static constexpr const char* RECORDER_DIRECTORY_NAME = "Recorder";
static constexpr const char* PLAYER_CONFIG_FILENAME = "gits_config.yml";
static constexpr const char* PLAYER_TEMPORARY_CONFIG_FILENAME =
    "gits_player_temporary_config_from_launcher.yml"; // For when we serialize the in-memory configuration into a temporary config file
static constexpr const char* GITS_PLAYER_WIN = "gitsPlayer.exe";
static constexpr const char* GITS_PLAYER_LINUX = "gitsPlayer";
static constexpr const char* GITS_RECORDER_WIN = "gitsRecorder.dll";
static constexpr const char* GITS_RECORDER_LINUX = "libGitsRecorder.so";
} // namespace filesystem_names

namespace yaml_constants {
static constexpr const char* OVERRIDES_KEY = "Overrides";
}

namespace steam_names {
static constexpr const char* EXECUTABLE = "steam";
static constexpr const char* PROCESS_NAME = "steam";
static constexpr const char* APPLAUNCH_ARGUMENT = "-applaunch";
static constexpr const char* STEAMAPPS_DIRECTORY = "steamapps";
static constexpr const char* STEAM_ROOT_ENVIRONMENT = "STEAM_ROOT";
static constexpr const char* PROC_DIRECTORY = "/proc";
static constexpr const char* COMM_FILENAME = "comm";
static constexpr const char* MANIFEST_VDF_FILENAME = "manifest.vdf";
static constexpr const char* APP_MANIFEST_PREFIX = "appmanifest_";
static constexpr const char* APP_MANIFEST_SUFFIX = ".acf";
static constexpr const char* VULKAN_LAYER_DIRECTORY = "VulkanLayer";
static constexpr const char* VK_LAYER_PATH_ENVIRONMENT = "VK_LAYER_PATH";
static constexpr const char* VK_INSTANCE_LAYERS_ENVIRONMENT = "VK_INSTANCE_LAYERS";
static constexpr const char* VK_INSTANCE_LAYERS_VALUE = "VK_LAYER_INTEL_vulkan_GITS_recorder";
static constexpr const char* LD_LIBRARY_PATH_ENVIRONMENT = "LD_LIBRARY_PATH";
static constexpr const char* HOME_STEAM_DIRECTORY = ".steam/steam";
static constexpr const char* HOME_DEBIAN_STEAM_DIRECTORY = ".steam/debian-installation";
static constexpr const char* HOME_LOCAL_STEAM_DIRECTORY = ".local/share/Steam";
} // namespace steam_names

enum class Api {
  UNKNOWN = 0,
  DIRECTX,
  VULKAN,
  OPENGL,
  COUNT
};

enum class GitsAction {
  CAPTURE = 0,
  PLAYBACK,
  SUBCAPTURE
};

enum class CaptureTargetType {
  EXECUTABLE = 0,
  STEAM_APP = 1,
};

enum class Path {
  // universal paths
  GITS_BASE = 0,
  // unique paths - independent of mode
  ARTIFACTS,
  TRACE,
  CAPTURE_TARGET,
  STEAM_PATH,
  // shared paths across modes
  CONFIG,
  INPUT_STREAM,
  OUTPUT_STREAM,
  // Custom
  GITS_LOG,
  CONFIG_EXPORT,
  ANALYSIS,
};

enum class MetaDataItem {
  CONFIG = 0,
  STATS,
  DIAGS
};

struct FileDialogKey {
  gits::gui::Path Path;
  gits::gui::GitsAction GitsAction;

  const std::string ImGuiKey() const {
    return "FileDialog_" + std::to_string(static_cast<size_t>(GitsAction)) + "_" +
           std::to_string(static_cast<size_t>(Path));
  }
};

struct CaptureCleanupOptions {
  bool CleanRecorderFiles = true;
  bool CleanRecorderConfig = true;
  bool CleanRecorderLog = false;
};

struct TemporaryConfigInfo {
  std::filesystem::path TemporaryConfigPath = "";
  bool OriginalNeedsRestoring = false;
  std::filesystem::path OriginalBackupPath = "";
};

} // namespace gits::gui
