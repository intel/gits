// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "guiActions.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cctype>
#include <filesystem>
#include <thread>
#include <fstream>
#include <optional>
#include <string>
#include <unordered_set>
#include <vector>

#ifdef _WIN32
#include <windows.h>
#include <shellapi.h>
#include <tlhelp32.h>
#else
#include <unistd.h>
#include <limits.h>
#include <sys/types.h>
#include <signal.h>
#endif

#include "imgui.h"
#include "ImGuiFileDialog.h"
#include "ImGuiFileDialogConfig.h"

#include "baseContext.h"
#include "baseEventBus.h"
#include "baseLabels.h"
#include "baseCommon.h"
#include "configOptions.h"
#include "configurator.h"
#include "fileActions.h"
#include "streamFile.h"

namespace gits::gui::gui_actions {

std::filesystem::path GetSteamInstallRoot(const std::filesystem::path& steamInstallRoot) {
#ifdef _WIN32
  const auto resolveWindowsRoot = [](const std::filesystem::path& candidate) {
    if (candidate.empty()) {
      return std::filesystem::path{};
    }

    std::error_code ec;
    if (std::filesystem::is_regular_file(candidate, ec) && candidate.filename() == "steam.exe") {
      return candidate.parent_path();
    }

    const auto steamExecutable = candidate / "steam.exe";
    if (std::filesystem::is_regular_file(steamExecutable, ec)) {
      return candidate;
    }

    return std::filesystem::path{};
  };

  if (!steamInstallRoot.empty()) {
    const auto resolved = resolveWindowsRoot(steamInstallRoot);
    if (!resolved.empty()) {
      LOG_INFO << "Steam install root resolved from explicit override: " << resolved.string();
      return resolved;
    }
  }

  const char* steamRoot = std::getenv(steam_names::STEAM_ROOT_ENVIRONMENT);
  if (steamRoot != nullptr && steamRoot[0] != '\0') {
    const auto resolved = resolveWindowsRoot(std::filesystem::path(steamRoot));
    if (!resolved.empty()) {
      LOG_INFO << "Steam install root resolved from STEAM_ROOT: " << resolved.string();
      return resolved;
    }
  }

  const auto readRegistrySteamPath = [](HKEY hive) {
    HKEY key = nullptr;
    if (RegOpenKeyExW(hive, L"SOFTWARE\\Valve\\Steam", 0, KEY_READ, &key) != ERROR_SUCCESS) {
      return std::filesystem::path{};
    }

    wchar_t installPath[MAX_PATH] = {};
    DWORD installPathSize = sizeof(installPath);
    DWORD valueType = 0;
    const LONG result = RegGetValueW(key, nullptr, L"InstallPath", RRF_RT_REG_SZ, &valueType,
                                     installPath, &installPathSize);
    RegCloseKey(key);
    if (result != ERROR_SUCCESS) {
      return std::filesystem::path{};
    }

    return std::filesystem::path(installPath);
  };

  for (const HKEY hive : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
    const auto resolved = resolveWindowsRoot(readRegistrySteamPath(hive));
    if (!resolved.empty()) {
      LOG_INFO << "Steam install root resolved from Windows registry: " << resolved.string();
      return resolved;
    }
  }

  const char* programFilesX86 = std::getenv("ProgramFiles(x86)");
  if (programFilesX86 != nullptr && programFilesX86[0] != '\0') {
    const auto resolved = resolveWindowsRoot(std::filesystem::path(programFilesX86) / "Steam");
    if (!resolved.empty()) {
      LOG_INFO << "Steam install root resolved from Program Files: " << resolved.string();
      return resolved;
    }
  }

  LOG_WARNING << "Steam install root could not be resolved from explicit override, STEAM_ROOT, "
                 "Windows registry, or Program Files";
  return {};
#else
  if (!steamInstallRoot.empty()) {
    LOG_INFO << "Steam install root resolved from explicit override: " << steamInstallRoot.string();
    return steamInstallRoot;
  }

  const char* pathEnv = std::getenv("PATH");
  if (pathEnv != nullptr && pathEnv[0] != '\0') {
    std::string pathValue(pathEnv);
    std::size_t start = 0;
    while (start <= pathValue.size()) {
      const auto end = pathValue.find(':', start);
      const std::string directory =
          pathValue.substr(start, end == std::string::npos ? end : end - start);
      start = end == std::string::npos ? pathValue.size() + 1 : end + 1;
      if (directory.empty()) {
        continue;
      }

      const auto steamBinary = std::filesystem::path(directory) / steam_names::EXECUTABLE;
      std::error_code ec;
      const auto resolvedSteamBinary = std::filesystem::weakly_canonical(steamBinary, ec);
      if (ec || !std::filesystem::exists(resolvedSteamBinary) ||
          ::access(resolvedSteamBinary.c_str(), X_OK) != 0) {
        continue;
      }

      std::filesystem::path current = resolvedSteamBinary.parent_path();
      while (true) {
        if (std::filesystem::exists(current / steam_names::STEAMAPPS_DIRECTORY)) {
          LOG_INFO << "Steam install root resolved from PATH at: " << current.string();
          return current;
        }

        const auto parent = current.parent_path();
        if (parent == current) {
          break;
        }
        current = parent;
      }
    }
  }

  const char* steamRoot = std::getenv(steam_names::STEAM_ROOT_ENVIRONMENT);
  if (steamRoot != nullptr && steamRoot[0] != '\0') {
    const auto resolvedRoot = std::filesystem::path(steamRoot);
    if (std::filesystem::exists(resolvedRoot / steam_names::STEAMAPPS_DIRECTORY)) {
      LOG_INFO << "Steam install root resolved from STEAM_ROOT: " << resolvedRoot.string();
      return resolvedRoot;
    }
  }

  const char* home = std::getenv("HOME");
  if (home != nullptr && home[0] != '\0') {
    const auto homeRoot = std::filesystem::path(home);
    const std::vector<std::filesystem::path> candidateRoots = {
        homeRoot / steam_names::HOME_STEAM_DIRECTORY,
        homeRoot / steam_names::HOME_DEBIAN_STEAM_DIRECTORY,
        homeRoot / steam_names::HOME_LOCAL_STEAM_DIRECTORY};
    for (const auto& root : candidateRoots) {
      if (std::filesystem::exists(root / steam_names::STEAMAPPS_DIRECTORY)) {
        LOG_INFO << "Steam install root resolved from HOME fallback: " << root.string();
        return root;
      }
    }
  }

  LOG_WARNING << "Steam install root could not be resolved from explicit override, PATH, "
                 "STEAM_ROOT, or HOME fallback";
  return {};
#endif
}

} // namespace gits::gui::gui_actions

namespace {
using namespace gits::gui;

std::optional<std::string> ParseQuotedValue(const std::string& text, const std::string& key) {
  const auto keyToken = "\"" + key + "\"";
  const auto keyPos = text.find(keyToken);
  if (keyPos == std::string::npos) {
    return std::nullopt;
  }
  const auto firstQuote = text.find('"', keyPos + keyToken.size());
  if (firstQuote == std::string::npos) {
    return std::nullopt;
  }
  const auto secondQuote = text.find('"', firstQuote + 1);
  if (secondQuote == std::string::npos) {
    return std::nullopt;
  }
  return text.substr(firstQuote + 1, secondQuote - firstQuote - 1);
}

std::optional<gui_actions::SteamAppInfo> ReadSteamAppManifest(const std::filesystem::path& path) {
  std::ifstream manifest(path);
  std::string line;
  std::optional<std::string> appId;
  std::optional<std::string> appName;
  while (!(appId && appName) && std::getline(manifest, line)) {
    if (!appId) {
      appId = ParseQuotedValue(line, "appid");
      if (!appId) {
        appId = ParseQuotedValue(line, "AppID");
      }
    }
    if (!appName) {
      appName = ParseQuotedValue(line, "name");
    }
  }

  if (!appId || !appName || appId->empty() || appName->empty()) {
    return std::nullopt;
  }
  return gui_actions::SteamAppInfo{*appId, *appName};
}

static constexpr const char* PLAYER_TEMPORARY_CONFIG_FILENAME =
    "gits_player_temporary_config_from_launcher.yml"; // For when we serialize the in-memory configuration into a temporary config file

#ifdef _WIN32
std::string QuoteWindowsPath(const std::string& path) {
  if (path.empty()) {
    return "\"\"";
  }
  std::string result = path;
  // If path ends with a backslash, we add a trailing dot
  // This way the ending quote doesn't get escaped, and when GITS Player relaunches itself, the path remains correct
  if (!result.empty() && result.back() == '\\') {
    result += '.';
  }
  return "\"" + result + "\"";
}
#endif

struct TemporaryConfigInfo {
  std::filesystem::path TemporaryConfigPath = "";
  bool OriginalNeedsRestoring = false;
  std::filesystem::path OriginalBackupPath = "";
};

std::string GetYamlStringFromConfig(const gits::Configuration& config,
                                    std::optional<YAML::Node> overrides) {
  YAML::Emitter emitter;
  bool result = gits::Configurator::Emit(emitter, config, true, overrides);

  if (!result) {
    LOG_ERROR << "Couldn't get YAML for the current configuration";
    return "";
  }
  return std::string(emitter.c_str());
}

std::string GetYamlStringFromConfig(const BaseContext::GitsActionConfiguration& config) {
  return GetYamlStringFromConfig(config.ModifiedGitsConfiguration, config.ModifiedOverrides);
}

TemporaryConfigInfo PrepareTemporaryConfigFile(const gits::Configuration& config,
                                               const std::filesystem::path& directory) {
  auto& context = BaseContext::GetBaseInstance();

  if (directory.empty()) {
    return TemporaryConfigInfo();
  }

  const auto tmpConfigPath = directory / PLAYER_TEMPORARY_CONFIG_FILENAME;

  if (!gits::Configurator::Save(tmpConfigPath, config)) {
    return TemporaryConfigInfo();
  }

  return {tmpConfigPath, false, ""};
}

void RunPlayer(const std::filesystem::path gitsPlayerPath,
               const std::filesystem::path streamPath,
               const gits::Configuration& configuration,
               ActionEvent::Type eventType,
               std::function<void(bool)> onFinished = nullptr,
               std::function<void(const std::string&)> onOutput = nullptr,
               std::uint64_t statusId = 0) {
  auto& context = BaseContext::GetBaseInstance();
  const auto tmpConfigInfo =
      PrepareTemporaryConfigFile(configuration, gitsPlayerPath.parent_path());
  if (tmpConfigInfo.TemporaryConfigPath.empty()) {
    LOG_ERROR << "Couldn't playback the stream, couldn't create a temporary config file";
    if (onFinished) {
      onFinished(false);
    } else {
      EventBus::GetInstance().publish(eventType, ActionEvent::State::Ended,
                                      ActionEvent::Result::RESULT_FAILURE, "", statusId);
    }
    return;
  }
  auto argsWithTmpConfig = std::vector<std::string>();

#ifdef _WIN32
  argsWithTmpConfig.push_back("--config=" +
                              QuoteWindowsPath(tmpConfigInfo.TemporaryConfigPath.string()));
  argsWithTmpConfig.push_back(QuoteWindowsPath(streamPath.string()));
#else
  argsWithTmpConfig.push_back("--config=" + tmpConfigInfo.TemporaryConfigPath.string());
  argsWithTmpConfig.push_back(streamPath.string());
#endif
  context.SetGITSLogText("");
  if (!onOutput) {
    onOutput = [&context](const std::string& log) { context.AddGITSLogText(log); };
  }

  FileActions::LaunchExecutableThreadCallbackOnExit(
      gitsPlayerPath, argsWithTmpConfig, gitsPlayerPath.parent_path(), std::move(onOutput), nullptr,
      nullptr,
      [eventType, tmpConfigInfo, statusId, onFinished = std::move(onFinished)](bool success) {
        std::error_code error;
        std::filesystem::remove(tmpConfigInfo.TemporaryConfigPath, error);
        if (onFinished) {
          onFinished(success);
          return;
        }
        // Check log for errors and publish result
        const std::string logText = BaseContext::GetBaseInstance().GetGITSLogText();
        bool oom = logText.find("E_OUTOFMEMORY") != std::string::npos;
        const auto result = oom || !success ? ActionEvent::Result::RESULT_FAILURE
                                            : ActionEvent::Result::RESULT_SUCCESS;
        EventBus::GetInstance().publish(eventType, ActionEvent::State::Ended, result,
                                        oom ? "E_OUTOFMEMORY" : "", statusId);
      });
}
} // namespace
namespace gits::gui::gui_actions {

#ifndef _WIN32
std::vector<pid_t> GetSteamProcessIds() {
  std::vector<pid_t> steamPids;
  std::error_code ec;
  std::filesystem::directory_iterator it(
      steam_names::PROC_DIRECTORY, std::filesystem::directory_options::skip_permission_denied, ec);
  const std::filesystem::directory_iterator end;

  for (; it != end; it.increment(ec)) {
    if (ec) {
      ec.clear();
      continue;
    }

    const auto filename = it->path().filename().string();
    if (filename.empty() || !std::all_of(filename.begin(), filename.end(),
                                         [](unsigned char c) { return std::isdigit(c) != 0; })) {
      continue;
    }

    std::ifstream commFile(it->path() / steam_names::COMM_FILENAME);
    if (!commFile.is_open()) {
      continue;
    }

    std::string processName;
    std::getline(commFile, processName);
    if (processName != steam_names::PROCESS_NAME) {
      continue;
    }

    try {
      steamPids.push_back(static_cast<pid_t>(std::stol(filename)));
    } catch (const std::exception&) {
      continue;
    }
  }

  return steamPids;
}
#endif

#ifdef _WIN32
static bool IsSteamClientProcessName(const wchar_t* exeName) {
  return _wcsicmp(exeName, L"steam.exe") == 0 || _wcsicmp(exeName, L"steamwebhelper.exe") == 0;
}
#endif

bool IsSteamProcessRunning() {
#ifdef _WIN32
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) {
    return false;
  }

  PROCESSENTRY32W entry = {};
  entry.dwSize = sizeof(entry);
  bool running = false;
  if (Process32FirstW(snapshot, &entry)) {
    do {
      if (IsSteamClientProcessName(entry.szExeFile)) {
        running = true;
        break;
      }
    } while (Process32NextW(snapshot, &entry));
  }
  CloseHandle(snapshot);
  return running;
#else
  return !GetSteamProcessIds().empty();
#endif
}

bool TerminateSteamProcess() {
#ifdef _WIN32
  HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (snapshot == INVALID_HANDLE_VALUE) {
    return false;
  }

  bool terminatedAny = false;
  PROCESSENTRY32W entry = {};
  entry.dwSize = sizeof(entry);
  if (Process32FirstW(snapshot, &entry)) {
    do {
      if (!IsSteamClientProcessName(entry.szExeFile)) {
        continue;
      }

      HANDLE process = OpenProcess(PROCESS_TERMINATE, FALSE, entry.th32ProcessID);
      if (process != nullptr) {
        if (TerminateProcess(process, 0)) {
          terminatedAny = true;
        }
        CloseHandle(process);
      }
    } while (Process32NextW(snapshot, &entry));
  }
  CloseHandle(snapshot);
  return terminatedAny || !IsSteamProcessRunning();
#else
  bool terminatedAny = false;
  const auto steamPids = GetSteamProcessIds();
  for (const auto pid : steamPids) {
    if (::kill(pid, SIGTERM) == 0 || errno == ESRCH) {
      terminatedAny = true;
    }
  }
  return terminatedAny || !IsSteamProcessRunning();
#endif
}

bool WaitForSteamToExit(std::chrono::seconds timeout) {
  const auto start = std::chrono::steady_clock::now();
  while (IsSteamProcessRunning()) {
    if (std::chrono::steady_clock::now() - start >= timeout) {
      LOG_WARNING << "Timed out waiting for Steam to exit after relaunch preparation";
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(200));
  }
  return true;
}

std::vector<SteamAppInfo> GetAvailableSteamApps(const std::filesystem::path& steamInstallRoot) {
#ifdef _WIN32
  std::vector<SteamAppInfo> apps;
  std::vector<std::filesystem::path> scanRoots;
  std::unordered_set<std::wstring> scanRootKeys;

  const auto addScanRoot = [&](std::filesystem::path scanRoot) {
    if (scanRoot.empty()) {
      return;
    }

    std::error_code ec;
    const auto canonicalRoot = std::filesystem::weakly_canonical(scanRoot, ec);
    const auto uniqueRoot = ec ? scanRoot : canonicalRoot;
    if (!std::filesystem::is_directory(uniqueRoot, ec)) {
      return;
    }

    const std::wstring key = uniqueRoot.wstring();
    if (scanRootKeys.insert(key).second) {
      scanRoots.push_back(uniqueRoot);
    }
  };

  if (!steamInstallRoot.empty()) {
    const auto primarySteamApps =
        std::filesystem::exists(steamInstallRoot / steam_names::STEAMAPPS_DIRECTORY)
            ? steamInstallRoot / steam_names::STEAMAPPS_DIRECTORY
            : steamInstallRoot;
    addScanRoot(primarySteamApps);

    const auto libraryFoldersPath = primarySteamApps / "libraryfolders.vdf";
    if (std::filesystem::is_regular_file(libraryFoldersPath)) {
      std::ifstream libraryFolders(libraryFoldersPath);
      std::string line;
      while (std::getline(libraryFolders, line)) {
        const auto pathToken = line.find("\"path\"");
        if (pathToken == std::string::npos) {
          continue;
        }
        const auto firstQuote = line.find('"', pathToken + 6);
        if (firstQuote == std::string::npos) {
          continue;
        }
        const auto secondQuote = line.find('"', firstQuote + 1);
        if (secondQuote == std::string::npos) {
          continue;
        }
        auto externalRootText = line.substr(firstQuote + 1, secondQuote - firstQuote - 1);
        std::size_t escapePos = 0;
        while ((escapePos = externalRootText.find("\\\\", escapePos)) != std::string::npos) {
          externalRootText.replace(escapePos, 2, "\\");
          ++escapePos;
        }

        auto externalRoot = std::filesystem::path(externalRootText);
        externalRoot /= steam_names::STEAMAPPS_DIRECTORY;
        if (std::filesystem::is_directory(externalRoot)) {
          addScanRoot(externalRoot);
        }
      }
    }
  }

  std::unordered_set<std::string> discoveredAppIds;

  for (const auto& scanRoot : scanRoots) {
    std::error_code ec;
    std::filesystem::directory_iterator it(scanRoot, ec);
    const std::filesystem::directory_iterator end;
    for (; it != end; it.increment(ec)) {
      if (ec) {
        ec.clear();
        continue;
      }
      const auto filename = it->path().filename().string();
      if (!it->is_regular_file(ec) || !filename.starts_with(steam_names::APP_MANIFEST_PREFIX) ||
          !filename.ends_with(steam_names::APP_MANIFEST_SUFFIX)) {
        ec.clear();
        continue;
      }

      const auto app = ReadSteamAppManifest(it->path());
      if (app && discoveredAppIds.insert(app->AppId).second) {
        apps.push_back(*app);
      }
    }
  }

  std::sort(apps.begin(), apps.end(),
            [](const SteamAppInfo& lhs, const SteamAppInfo& rhs) { return lhs.Name < rhs.Name; });
  LOG_INFO << "Steam app discovery complete. Found " << apps.size() << " app(s)";
  return apps;
#else
  std::vector<SteamAppInfo> apps;
  const std::filesystem::path scanRoot =
      !steamInstallRoot.empty() &&
              std::filesystem::exists(steamInstallRoot / steam_names::STEAMAPPS_DIRECTORY)
          ? steamInstallRoot / steam_names::STEAMAPPS_DIRECTORY
          : steamInstallRoot;
  LOG_INFO << "Steam app scan root: " << scanRoot.string();
  if (scanRoot.empty() || !std::filesystem::exists(scanRoot)) {
    LOG_WARNING << "Steam app scan root does not exist or is empty";
    return apps;
  }

  const auto isSteamManifest = [](const std::filesystem::path& path) {
    const auto filename = path.filename().string();
    return filename == steam_names::MANIFEST_VDF_FILENAME ||
           (filename.starts_with(steam_names::APP_MANIFEST_PREFIX) &&
            filename.ends_with(steam_names::APP_MANIFEST_SUFFIX));
  };

  std::error_code ec;
  std::filesystem::recursive_directory_iterator it(
      scanRoot, std::filesystem::directory_options::skip_permission_denied, ec);
  std::filesystem::recursive_directory_iterator end;

  for (; it != end; it.increment(ec)) {
    if (ec) {
      ec.clear();
      continue;
    }

    const auto& path = it->path();
    if (!it->is_regular_file(ec) || !isSteamManifest(path)) {
      ec.clear();
      continue;
    }

    const auto app = ReadSteamAppManifest(path);
    if (!app) {
      LOG_WARNING << "Steam manifest did not yield usable app ID/name: " << path.string();
      continue;
    }

    LOG_INFO << "Discovered Steam app: " << app->Name << " (" << app->AppId << ")";
    apps.push_back(*app);
  }

  std::sort(apps.begin(), apps.end(),
            [](const SteamAppInfo& lhs, const SteamAppInfo& rhs) { return lhs.Name < rhs.Name; });

  LOG_INFO << "Steam app discovery complete. Found " << apps.size() << " app(s)";
  return apps;
#endif
}

bool IsValidGITSBasePath(const std::filesystem::path& path) {
  if (path.empty()) {
    return false;
  }
#ifdef _WIN32
  const auto playerExecutablePath = path / "Player" / filesystem_names::GITS_PLAYER_WIN;
  const auto recorderDLLPath = path / "Recorder" / filesystem_names::GITS_RECORDER_WIN;
#else
  const auto playerExecutablePath = path / "Player" / filesystem_names::GITS_PLAYER_LINUX;
  const auto recorderDLLPath = path / "Recorder" / filesystem_names::GITS_RECORDER_LINUX;
#endif

  return std::filesystem::exists(playerExecutablePath) && std::filesystem::exists(recorderDLLPath);
}

bool DetectBasePaths() {
  // the parent folder of the folder in which the executable being run is:
  // Get the parent folder of the folder in which the executable is being run
#ifdef _WIN32
  char exePath[MAX_PATH];
  GetModuleFileNameA(nullptr, exePath, MAX_PATH);
  std::filesystem::path exeDir = std::filesystem::path(exePath).parent_path();
#else
  char exePath[PATH_MAX];
  ssize_t count = readlink("/proc/self/exe", exePath, PATH_MAX);
  std::filesystem::path exeDir =
      std::filesystem::path(std::string(exePath, (count > 0) ? count : 0)).parent_path();
#endif
  auto& context = BaseContext::GetBaseInstance();
  auto basePath = context.GetPathSafe(Path::GITS_BASE);
  auto detected = !basePath.empty() && IsValidGITSBasePath(basePath);
  if (!detected) {
    detected = IsValidGITSBasePath(exeDir);
    if (detected) {
      context.SetPath(exeDir, Path::GITS_BASE);
      LOG_DEBUG << "Detected base path from executable location: " << exeDir;
    }
  }
  if (!detected) {
    const auto buildDir = exeDir.parent_path().parent_path();
    auto possibleDistFoldernames = {"dist",      "install",      "dist_debug",
                                    "distDebug", "dist_release", "distRelease"};
    for (const auto& distFoldername : possibleDistFoldernames) {
      const auto distDir = buildDir / distFoldername;
      detected = IsValidGITSBasePath(distDir);
      if (detected) {
        context.SetPath(distDir, Path::GITS_BASE);
        LOG_DEBUG << "Detected base path from build/dist relative location: " << distDir;
        break;
      }
    }
  }
  if (!detected) {
    LOG_WARNING << "Could not detect GITS base path. Please set it manually.";
    context.SetPath("", Path::GITS_BASE);
  } else {
    const auto playerConfigPath =
        context.GetPathSafe(Path::GITS_BASE) / "Player" / filesystem_names::PLAYER_CONFIG_FILENAME;
    if (!std::filesystem::exists(context.GetPathSafe(Path::CONFIG, GitsAction::PLAYBACK))) {
      context.SetPath(playerConfigPath, Path::CONFIG, GitsAction::PLAYBACK);
    }
    if (!std::filesystem::exists(context.GetPathSafe(Path::CONFIG, GitsAction::SUBCAPTURE))) {
      context.SetPath(playerConfigPath, Path::CONFIG, GitsAction::SUBCAPTURE);
    }
  }

  if (!detected) {
    context.SetStatusMessage("Could not detect GITS base path. Please set it manually.");
  }
  return detected;
}

void ResetBasePaths() {
  auto& context = BaseContext::GetBaseInstance();
  context.SetPath("", Path::GITS_BASE);
  DetectBasePaths();
  context.SendAllPathsSetEvents();

  LoadConfigFile(context.SelectedAction);
}

void LoadConfigFile(GitsAction gitsAction) {
  auto& baseContext = BaseContext::GetBaseInstance();
  auto& configurationForMode = baseContext.ConfigurationForAction(gitsAction);

  auto filePath = baseContext.GetPathSafe(Path::CONFIG, gitsAction);
  if (filePath.empty()) {
    configurationForMode.BaseGitsConfigurationStr = "// No file specified.";
    return;
  }

  if (!std::filesystem::exists(filePath)) {

    configurationForMode.BaseGitsConfigurationStr =
        "File:\n> " + filePath.string() + "\ndoesn't exist";
    return;
  }

  auto fhandle = std::ifstream(filePath);
  if (fhandle.is_open()) {
    const std::string str((std::istreambuf_iterator<char>(fhandle)),
                          std::istreambuf_iterator<char>());
    YAML::Node yaml;
    try {
      yaml = YAML::Load(str);
    } catch (const YAML::Exception& e) {
      configurationForMode.BaseGitsConfigurationStr =
          "Couldn't load configuration YAML from file:\n>" + filePath.string() + "\nError:\n" +
          e.what();
      return;
    }
    if (gits::Configurator::LoadInto(yaml, &configurationForMode.BaseGitsConfiguration)) {
      std::optional<YAML::Node> baseOverrides = std::nullopt;
      if (yaml["Overrides"]) {
        baseOverrides = YAML::Clone(yaml["Overrides"]);
        configurationForMode.BaseOverrides = baseOverrides.value();
        configurationForMode.ModifiedOverrides = YAML::Clone(yaml["Overrides"]);
      }
      configurationForMode.BaseGitsConfigurationStr =
          GetYamlStringFromConfig(configurationForMode.BaseGitsConfiguration, baseOverrides);
      configurationForMode.ModifiedGitsConfiguration = configurationForMode.BaseGitsConfiguration;
      baseContext.UpdateInMemoryConfig(gitsAction);
    } else {
      configurationForMode.BaseGitsConfigurationStr =
          "Couldn't deserialize configuration from file:\n>" + filePath.string();
    }
  } else {
    configurationForMode.BaseGitsConfigurationStr =
        "// Could not open file:\n> " + filePath.string();
  }

  config_options::SetLauncherDefaults(gitsAction);
  EventBus::GetInstance().publish(ContextEvent::Type::ConfigFileLoaded, gitsAction);
}

void LoadConfigFromMemory(GitsAction gitsAction) {
  auto& baseContext = BaseContext::GetBaseInstance();
  auto& configurationForMode = baseContext.ConfigurationForAction(gitsAction);

  configurationForMode.ModifiedGitsConfigurationStr = configurationForMode.BaseGitsConfigurationStr;
}

std::optional<std::string> ProcessFileDialog(std::string imGuiDialogKey) {
  std::optional<std::string> result = std::nullopt;
  const auto& parentSize = ImGui::GetWindowSize();
  const auto defaultScale = 0.75f;
  const auto minScale = 0.5f;
  const auto maxScale = 1.0f;
  ImGui::SetNextWindowSize(ImVec2(parentSize.x * defaultScale, parentSize.y * defaultScale),
                           ImGuiCond_FirstUseEver);
  if (ImGuiFileDialog::Instance()->Display(
          imGuiDialogKey, 32, ImVec2(parentSize.x * minScale, parentSize.y * minScale),
          ImVec2(parentSize.x * maxScale, parentSize.y * maxScale))) {
    if (ImGuiFileDialog::Instance()->IsOk()) {
      result = ImGuiFileDialog::Instance()->GetFilePathName();
    }
    ImGuiFileDialog::Instance()->Close();
  }
  return result;
}

std::optional<PathEvent> FileDialogs() {
  auto& context = BaseContext::GetBaseInstance();
  if (!context.CurrentFileDialogKey.has_value()) {
    return std::nullopt;
  }
  auto key = context.CurrentFileDialogKey.value();
  if (!ProcessFileDialog(key.ImGuiKey())) {
    return std::nullopt;
  }

  auto path = ImGuiFileDialog::Instance()->GetFilePathName();
  if (path.empty()) {
    path = ImGuiFileDialog::Instance()->GetCurrentPath();
  }
  if (path.empty()) {
    return std::nullopt;
  }

  auto event = PathEvent(key.Path, key.GitsAction, path);
  if (key.Path == Path::GITS_BASE) {
    context.SetPath(path, Path::GITS_BASE);
    DetectBasePaths();
    context.SendAllPathsSetEvents();
  } else if (key.Path == Path::GITS_LOG) {
    if (!context.SaveLogToFile(path)) {
      LOG_ERROR << "Could not export log to " << path;
    }
  } else if (key.Path == Path::CONFIG_EXPORT) {
    EventBus::GetInstance().publish(PathEvent(key.Path, key.GitsAction, path));
  } else {
    context.SetPath(path, key.Path, key.GitsAction);
  }
  return event;
}

bool SetupFileDialogPath(Path path,
                         GitsAction gitsAction,
                         IGFD::FileDialogConfig* dlgConfig,
                         const std::filesystem::path& customPath) {
  auto contextPath = BaseContext::GetBaseInstance().GetPathSafe(path, gitsAction);
  if (!customPath.empty()) {
    contextPath = customPath;
  }
  if (contextPath.empty()) {
    dlgConfig->path = "";
  } else {
    dlgConfig->path = contextPath.string();
  }
  return true;
}

void ShowFileDialog(FileDialogKey key, const std::filesystem::path& path) {
  auto& context = BaseContext::GetBaseInstance();

  context.CurrentFileDialogKey = key;

  std::optional<std::string> ext;
  IGFD::FileDialogConfig dlgConfig;
  dlgConfig.flags = ImGuiFileDialogFlags_Modal;
  bool proceed = false;

  proceed = SetupFileDialogPath(key.Path, key.GitsAction, &dlgConfig, path);
  switch (key.Path) {
  case Path::CAPTURE_TARGET:
#ifdef _WIN32
    ext = ".exe";
#else
    // We need to use a regex here to also catch files without extension
    ext = "((.*))";
#endif
    break;
  case Path::CONFIG:
    ext = ".yml";
    break;
  case Path::INPUT_STREAM:
    ext = std::string("GITS streams{") + STREAM_FILE_EXTENSION + "," + GITS2_STREAM_FILE_EXTENSION +
          "}";
    break;
  case Path::GITS_LOG:
    ext = ".txt";
    break;
  case Path::CONFIG_EXPORT:
    ext = ".yml";
    break;
  default:
    break;
  }

  if (ext.has_value()) {
    dlgConfig.filePathName = dlgConfig.path;
  }

  const auto title = Labels::DialogTitle(key);
  if (proceed) {
    ImGuiFileDialog::Instance()->OpenDialog(
        key.ImGuiKey(), title, ext.has_value() ? ext.value().c_str() : nullptr, dlgConfig);
  }
}

void PlaybackStreamAsync(const std::filesystem::path streamPath,
                         const Configuration& configuration,
                         std::function<void(bool)> onFinished,
                         std::function<void(const std::string&)> onOutput) {
  auto& context = BaseContext::GetBaseInstance();
  const auto& gitsPlayerPath = context.GetGITSPlayerPath();

  if (gitsPlayerPath.empty()) {
    LOG_ERROR << "Playback called with no player set";
    if (onFinished) {
      onFinished(false);
    }
    return;
  }

  LOG_INFO << "Playing back stream: " << streamPath.string();
  RunPlayer(gitsPlayerPath, streamPath, configuration, ActionEvent::Type::Playback,
            std::move(onFinished), std::move(onOutput));
}

void AnalyzeStreamAsync(const std::filesystem::path streamPath,
                        const std::filesystem::path outputPath,
                        Configuration configuration,
                        bool generateScreenshots,
                        bool generateTrace,
                        std::uint64_t statusId) {
  auto& context = BaseContext::GetBaseInstance();

  configuration.common.shared.screenshots.enabled = generateScreenshots;
  configuration.common.shared.screenshots.format = ImageFormat::JPEG;
  configuration.common.shared.screenshots.frames =
      "1-123456"; // current implementation in the hope it's long enough
  configuration.common.player.outputDir = (outputPath / "screenshots").string();

  // currently not needed, as the screenshots will indicate the frames
  configuration.common.shared.trace.enabled = generateTrace;
  configuration.common.player.outputTracePath = (outputPath / "trace").string();

  const auto& gitsPlayerPath = context.GetGITSPlayerPath();

  if (gitsPlayerPath.empty()) {
    LOG_ERROR << "Anazlye called with no player set";
    EventBus::GetInstance().publish(ActionEvent::Type::StudioAnalysisExecuted,
                                    ActionEvent::State::Ended, ActionEvent::Result::RESULT_FAILURE,
                                    "", statusId);
    return;
  }

  LOG_INFO << "Running stream analysis for stream: " << streamPath.string();
  RunPlayer(gitsPlayerPath, streamPath, configuration, ActionEvent::Type::StudioAnalysisExecuted,
            nullptr, nullptr, statusId);
}

std::string CreateEmailBodyWithLog(const std::string& bodyText, const std::string& logText) {
  return bodyText + logText;
}

void SendEmail(const std::string& recipient, const std::string& subject, const std::string& body) {
  auto urlEncode = [](const std::string& str) -> std::string {
    std::string encoded;
    encoded.reserve(str.size() * 3);
    for (unsigned char c : str) {
      if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '-' ||
          c == '_' || c == '.' || c == '~') {
        encoded += static_cast<char>(c);
      } else if (c == ' ') {
        encoded += "%20";
      } else if (c == '\n') {
        encoded += "%0A";
      } else if (c == '\r') {
      } else {
        char buf[4];
        snprintf(buf, sizeof(buf), "%%%02X", c);
        encoded += buf;
      }
    }
    return encoded;
  };

  std::string mailto =
      "mailto:" + recipient + "?subject=" + urlEncode(subject) + "&body=" + urlEncode(body);
#ifdef _WIN32
  ShellExecuteA(nullptr, "open", mailto.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
#else
  std::string command = "xdg-open \"" + mailto + "\"";
  if (std::system(command.c_str()) != 0) {
    LOG_WARNING << "Failed to open email client via xdg-open";
  }
#endif
}

void SendLogByEmail(const std::string& recipient,
                    const std::string& subject,
                    const std::string& body) {
  SendEmail(recipient, subject, body);
  LOG_INFO << "Opening email client to send log to " << Labels::EMAIL_LOG_RECIPIENT;
}

void RestoreOriginalConfigIfNeeded(const TemporaryConfigInfo& tmpConfigInfo) {
  if (tmpConfigInfo.TemporaryConfigPath.empty()) {
    LOG_ERROR << "Couldn't restore original config file. Path to the temporary file is empty";
    return;
  }
  if (!tmpConfigInfo.OriginalNeedsRestoring) {
    std::error_code removeError;
    std::filesystem::remove(tmpConfigInfo.TemporaryConfigPath, removeError);
    return;
  }
  if (tmpConfigInfo.OriginalBackupPath.empty()) {
    LOG_ERROR << "Couldn't restore original config file. Path to the backup file is empty";
    return;
  }
  if (!std::filesystem::exists(tmpConfigInfo.OriginalBackupPath)) {
    LOG_ERROR << "Couldn't restore original config file. Backup file does not exist: "
              << tmpConfigInfo.OriginalBackupPath;
    return;
  }
  try {
    std::filesystem::copy_file(tmpConfigInfo.OriginalBackupPath, tmpConfigInfo.TemporaryConfigPath,
                               std::filesystem::copy_options::overwrite_existing);
    std::filesystem::remove(tmpConfigInfo.OriginalBackupPath);
  } catch (const std::filesystem::filesystem_error& e) {
    LOG_ERROR << "Couldn't restore original config file. Error: " << e.what();
  } catch (const std::exception& e) {
    LOG_ERROR << "Couldn't restore original config file. Error " << e.what();
  } catch (...) {
    LOG_ERROR << "Couldn't restore original config file. Unknown error occurred.";
  }
}

void OpenURL(const std::string& url) {
#ifdef _WIN32
  const int result = system(("start " + url).c_str());
#else
  const int result = system(("xdg-open " + url).c_str());
#endif
  if (result != 0) {
    LOG_ERROR << "Couldn't open URL: " << url;
  }
}

bool OpenFolder(const std::filesystem::path& path) {
  std::filesystem::path normalizedPath = path;
  normalizedPath.make_preferred();

  if (normalizedPath.empty()) {
    LOG_ERROR << "Couldn't open directory. No path was provided.";

    return false;
  }

  if (!std::filesystem::exists(normalizedPath)) {
    LOG_ERROR << "Given directory: " << normalizedPath << " doesn't exist.";

    return false;
  }

  if (!std::filesystem::is_directory(normalizedPath)) {
    LOG_ERROR << "Given path: " << normalizedPath << " is not a directory";

    return false;
  }

#ifdef _WIN32
  int result = system(("explorer " + normalizedPath.string()).c_str());
#else
  int result = system(("xdg-open " + normalizedPath.string()).c_str());
#endif

  return result == 0;
}

bool OpenFolder(const std::string& path) {
  return OpenFolder(std::filesystem::path(path));
}

} // namespace gits::gui::gui_actions
