// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "captureActions.h"

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdlib>
#include <cwchar>
#include <optional>
#include <thread>
#include <unordered_set>

#ifdef _WIN32
#include <windows.h>
#include <tlhelp32.h>
#endif

#include "baseContext.h"
#include "configurator.h"
#include "fileActions.h"
#include <yaml-cpp/yaml.h>
#include "baseEventBus.h"
#include "baseLabels.h"

namespace gits::gui::capture_actions {
namespace {

std::optional<std::filesystem::path> GetRecorderDirectoryPath(
    const std::filesystem::path& gitsBasePath, Api api) {
  const auto recorderDirectoryName = GetRecorderDirectoryNameForApi(api);
  if (recorderDirectoryName.empty()) {
    LOG_ERROR << "Couldn't determine recorder directory for the selected API";
    return std::nullopt;
  }

  const auto recorderDirectory =
      gitsBasePath / filesystem_names::RECORDER_DIRECTORY_NAME / recorderDirectoryName;
  if (!FileActions::Exists(recorderDirectory)) {
    LOG_ERROR << "Recorder directory for selected API: " << recorderDirectory.string()
              << " doesn't exist";
    return std::nullopt;
  }

  return recorderDirectory;
}

std::optional<uint32_t> FindMatchingProcessPid(const std::filesystem::path& executablePath) {
#ifdef _WIN32
  std::error_code targetPathError;
  auto targetProcessPath =
      std::filesystem::weakly_canonical(executablePath, targetPathError).wstring();
  if (targetPathError) {
    targetProcessPath = executablePath.wstring();
  }

  HANDLE processSnapshot = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
  if (processSnapshot == INVALID_HANDLE_VALUE) {
    LOG_WARNING << Labels::LOG_CAPTURE_MONITORING_PROCESS_SNAPSHOT_FAILURE;
    return std::nullopt;
  }

  PROCESSENTRY32W processEntry = {};
  processEntry.dwSize = sizeof(PROCESSENTRY32W);

  if (Process32FirstW(processSnapshot, &processEntry)) {
    do {
      HANDLE processHandle =
          OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, processEntry.th32ProcessID);
      if (processHandle != nullptr) {
        std::wstring runningProcessPath(32768, L'\0');
        DWORD runningProcessPathLength = static_cast<DWORD>(runningProcessPath.size());
        if (QueryFullProcessImageNameW(processHandle, 0, runningProcessPath.data(),
                                       &runningProcessPathLength) != 0) {
          runningProcessPath.resize(runningProcessPathLength);

          std::error_code runningPathError;
          const auto normalizedRunningProcessPath =
              std::filesystem::weakly_canonical(std::filesystem::path(runningProcessPath),
                                                runningPathError)
                  .wstring();

          const auto& candidatePath =
              runningPathError ? runningProcessPath : normalizedRunningProcessPath;

          if (_wcsicmp(candidatePath.c_str(), targetProcessPath.c_str()) == 0) {
            const auto pid = processEntry.th32ProcessID;
            CloseHandle(processHandle);
            CloseHandle(processSnapshot);
            return pid;
          }
        }
        CloseHandle(processHandle);
      }
    } while (Process32NextW(processSnapshot, &processEntry));
  }

  CloseHandle(processSnapshot);
  return std::nullopt;
#else
  std::error_code targetPathError;
  const auto normalizedTargetProcessPath =
      std::filesystem::weakly_canonical(executablePath, targetPathError);
  const auto targetProcessPath = targetPathError ? executablePath : normalizedTargetProcessPath;

  std::error_code procError;
  std::filesystem::directory_iterator procIterator(steam_names::PROC_DIRECTORY, procError);
  if (procError) {
    LOG_WARNING << Labels::LOG_CAPTURE_MONITORING_PROC_ENUMERATION_FAILURE;
    return std::nullopt;
  }

  for (const auto& procEntry : procIterator) {
    const auto pidDirName = procEntry.path().filename().string();
    const bool isPidDirectory =
        !pidDirName.empty() && std::all_of(pidDirName.begin(), pidDirName.end(), [](char c) {
          return std::isdigit(static_cast<unsigned char>(c)) != 0;
        });
    if (!isPidDirectory) {
      continue;
    }

    std::error_code symlinkError;
    auto candidateExePath = std::filesystem::read_symlink(procEntry.path() / "exe", symlinkError);
    if (symlinkError) {
      continue;
    }

    std::error_code candidatePathError;
    const auto normalizedCandidatePath =
        std::filesystem::weakly_canonical(candidateExePath, candidatePathError);
    const auto& candidatePath = candidatePathError ? candidateExePath : normalizedCandidatePath;

    if (candidatePath == targetProcessPath) {
      return static_cast<uint32_t>(std::stoul(pidDirName));
    }
  }

  return std::nullopt;
#endif
}

} // namespace

std::string GetRecorderDirectoryNameForApi(Api api) {
#ifdef _WIN32
  const std::map<gits::gui::Api, std::string> recorderDirectoryForApi{
      {gits::gui::Api::UNKNOWN, ""},
      {gits::gui::Api::DIRECTX, "FilesToCopyDirectX"},
      {gits::gui::Api::OPENGL, "FilesToCopyOGL"},
      {gits::gui::Api::VULKAN, "FilesToCopyVulkan"}};
#else
  const std::map<gits::gui::Api, std::string> recorderDirectoryForApi{
      {gits::gui::Api::UNKNOWN, ""},
      {gits::gui::Api::DIRECTX, ""},
      {gits::gui::Api::OPENGL, "OpenGL"},
      {gits::gui::Api::VULKAN, "Vulkan"}};
#endif

  return recorderDirectoryForApi.at(api);
}

std::filesystem::path GetRecorderLogDirectory() {
  auto& context = BaseContext::GetBaseInstance();
  const auto targetDirectory = context.GetPathSafe(Path::CAPTURE_TARGET).parent_path();
  const bool steamCapture = context.SelectedCaptureTargetType == CaptureTargetType::STEAM_APP;

#ifdef _WIN32
  // Outside of Steam captures the recorder files are copied next to the target executable.
  if (!steamCapture) {
    return targetDirectory;
  }
#endif

  const auto gitsBasePath = context.GetPathSafe(Path::GITS_BASE);
  const auto recorderDirectoryName =
      steamCapture ? std::string(steam_names::VULKAN_LAYER_DIRECTORY)
                   : GetRecorderDirectoryNameForApi(context.SelectedApiForCapture);
  const auto recorderDirectory =
      gitsBasePath / filesystem_names::RECORDER_DIRECTORY_NAME / recorderDirectoryName;
  if (!gitsBasePath.empty() && !recorderDirectoryName.empty() &&
      std::filesystem::exists(recorderDirectory)) {
    return recorderDirectory;
  }

  return targetDirectory;
}

bool UpdateConfigDumpPath() {
  auto& context = BaseContext::GetBaseInstance();

  // TODO: Think of a better way of handling modifying the config from different places
  auto optCaptureConfigPath = context.GetPath(Path::CONFIG, gits::gui::GitsAction::CAPTURE);
  auto optCaptureOutputPath = context.GetPath(Path::OUTPUT_STREAM, gits::gui::GitsAction::CAPTURE);

  if (!optCaptureConfigPath.has_value()) {
    LOG_ERROR << "Error updating the capture output path. No config file path was specified.";
    return false;
  }
  if (!optCaptureOutputPath.has_value()) {
    LOG_ERROR << "No capture output path was specified";
    return false;
  }
  const auto& captureConfigPath = optCaptureConfigPath.value();
  const auto& captureOutputPath = optCaptureOutputPath.value();

  if (captureOutputPath.empty()) {
    LOG_ERROR << "No capture output path was specified";

    return false;
  }

  if (captureConfigPath.empty()) {
    LOG_ERROR << "Error updating the capture output path. No config file path was specified.";

    return false;
  }

  if (!std::filesystem::exists(captureConfigPath)) {
    LOG_ERROR
        << "Error updating the capture output path. Specified capture config file doesn't exist";

    return false;
  }

  // Update the config dump directory path to the specified path + the gits special formatting
  return FileActions::UpdateConfigYamlPath(captureConfigPath,
                                           {"Common", "Recorder", "DumpDirectoryPath"},
                                           (captureOutputPath / "%n%_%p%").string(), true);
}

bool CopyRecorderFiles(const std::filesystem::path& gitsBasePath,
                       const std::filesystem::path& targetDirectory,
                       Api api) {
  if (!FileActions::Exists(gitsBasePath)) {
    LOG_ERROR << "GITS base path: " << gitsBasePath.string() << " doesn't exist";

    return false;
  }

  const auto apiDirectory = GetRecorderDirectoryPath(gitsBasePath, api);
  if (!apiDirectory.has_value()) {
    return false;
  }

  if (!FileActions::Exists(targetDirectory)) {
    LOG_ERROR << "Target directory: " << targetDirectory << " doesn't exist";

    return false;
  }

  // Copy recorder files, excluding gits_config.yml to avoid overwriting any existing config (launcher will create its own temporary config file)
  std::unordered_set<std::string> excludedFiles{filesystem_names::RECORDER_CONFIG_FILENAME};
  if (!FileActions::CopyDirectoryContentsSafe(apiDirectory.value(), targetDirectory,
                                              excludedFiles)) {
    LOG_ERROR << "Couldn't copy recorder files to the target directory";

    return false;
  }

  return true;
}

namespace {

bool YamlNodeExists(const YAML::Node& node,
                    const std::vector<std::string>& path,
                    std::size_t level = 0) {
  if (!node) {
    return false;
  }

  if (level >= path.size()) {
    return true;
  }

  if (!node.IsMap()) {
    return false;
  }

  const YAML::Node child = node[path[level]];
  return YamlNodeExists(child, path, level + 1);
}

std::string TrimWhitespace(const std::string& value) {
  const auto begin = value.find_first_not_of(" \t\r\n");
  if (begin == std::string::npos) {
    return {};
  }

  const auto end = value.find_last_not_of(" \t\r\n");
  return value.substr(begin, end - begin + 1);
}

std::string NormalizeProcessNameForComparison(const std::string& processName) {
  std::string normalized = TrimWhitespace(processName);

  if (normalized.size() >= 2 && ((normalized.front() == '"' && normalized.back() == '"') ||
                                 (normalized.front() == '\'' && normalized.back() == '\''))) {
    normalized = normalized.substr(1, normalized.size() - 2);
    normalized = TrimWhitespace(normalized);
  }

  const auto pathStripped = std::filesystem::path(normalized).filename().string();
  normalized = TrimWhitespace(pathStripped);

  std::transform(normalized.begin(), normalized.end(), normalized.begin(),
                 [](unsigned char ch) { return static_cast<char>(std::tolower(ch)); });
  return normalized;
}

std::unordered_set<std::string> GetIgnoredRecorderProcessesFromOverrides() {
  std::unordered_set<std::string> ignoredProcesses;

  auto& context = BaseContext::GetBaseInstance();
  auto& captureConfiguration = context.ConfigurationForAction(GitsAction::CAPTURE);

  const YAML::Node& overrides = captureConfiguration.ModifiedOverrides.IsSequence()
                                    ? captureConfiguration.ModifiedOverrides
                                    : captureConfiguration.BaseOverrides;
  if (!overrides || !overrides.IsSequence()) {
    return ignoredProcesses;
  }

  for (const auto& overrideEntry : overrides) {
    const YAML::Node executableNode = overrideEntry["Executable"];
    if (!YamlNodeExists(overrideEntry, {"Config", "Common", "Recorder", "Enabled"}) ||
        !executableNode || !executableNode.IsScalar()) {
      continue;
    }

    try {
      if (overrideEntry["Config"]["Common"]["Recorder"]["Enabled"].as<bool>()) {
        continue;
      }
    } catch (const YAML::Exception&) {
      continue;
    }

    const auto normalizedExecutable =
        NormalizeProcessNameForComparison(executableNode.as<std::string>());
    if (!normalizedExecutable.empty()) {
      ignoredProcesses.insert(normalizedExecutable);
    }
  }

  return ignoredProcesses;
}

std::optional<std::string> GetConfiguredProcessNameFromLog(const std::string& log) {
  const std::string searchPattern = "GITS configured for process: ";
  const auto markerPos = log.find(searchPattern);
  if (markerPos == std::string::npos) {
    return std::nullopt;
  }

  const auto valueStart = markerPos + searchPattern.length();
  const auto valueEnd = log.find('\n', valueStart);
  const auto processName =
      log.substr(valueStart, (valueEnd == std::string::npos) ? (log.length() - valueStart)
                                                             : (valueEnd - valueStart));
  const auto trimmed = TrimWhitespace(processName);
  if (trimmed.empty()) {
    return std::nullopt;
  }

  return trimmed;
}

} // namespace

std::filesystem::path FindLatestRecorderLog(std::filesystem::path directory) {
  const auto ignoredProcesses = GetIgnoredRecorderProcessesFromOverrides();

  try {
    std::vector<std::pair<std::filesystem::path, std::filesystem::file_time_type>> candidates;
    for (const auto& item : std::filesystem::directory_iterator(directory)) {
      if (item.path().extension() == ".log" &&
          item.path().string().find("gits_") != std::string::npos) {
        candidates.emplace_back(item.path(), item.last_write_time());
      }
    }

    std::sort(candidates.begin(), candidates.end(),
              [](const auto& lhs, const auto& rhs) { return lhs.second > rhs.second; });

    // Logs that don't name their process are only used when no other log qualifies.
    std::filesystem::path logWithoutProcessName;
    for (const auto& candidate : candidates) {
      std::ifstream file(candidate.first);
      if (!file.is_open()) {
        continue;
      }

      const std::string logContent((std::istreambuf_iterator<char>(file)),
                                   std::istreambuf_iterator<char>());
      const auto configuredProcess = GetConfiguredProcessNameFromLog(logContent);
      if (!configuredProcess.has_value()) {
        if (logWithoutProcessName.empty()) {
          logWithoutProcessName = candidate.first;
        }
        continue;
      }

      if (ignoredProcesses.contains(NormalizeProcessNameForComparison(*configuredProcess))) {
        LOG_INFO << "Skipping recorder log for recorder-disabled process '" << *configuredProcess
                 << "': " << candidate.first;
        continue;
      }

      LOG_INFO << "Latest recorder log file found: " << candidate.first;
      return candidate.first;
    }

    if (logWithoutProcessName.empty()) {
      LOG_ERROR << "Couldn't find any recorder log after applying recorder-disabled process "
                   "filtering";
      return std::filesystem::path();
    }

    LOG_INFO << "Latest recorder log file found: " << logWithoutProcessName;
    return logWithoutProcessName;
  } catch (const std::filesystem::filesystem_error& e) {
    LOG_ERROR << "Error while trying to find the latest recorder log. Error: " << e.what();
    return std::filesystem::path();
  }
}

std::optional<std::filesystem::path> GetStreamDirectoryFromLog(const std::string& log) {
  const std::string searchPattern = "Stream will be written to: ";

  size_t pos = log.find(searchPattern);
  if (pos != std::string::npos) {
    // Move to the start of the path
    pos += searchPattern.length();

    // Find the end of the line
    size_t endPos = log.find('\n', pos);
    if (endPos == std::string::npos) {
      endPos = log.length();
    }

    // Extract the path
    std::string pathStr = log.substr(pos, endPos - pos);

    // Remove any trailing whitespace/carriage return
    while (!pathStr.empty() &&
           (pathStr.back() == '\r' || pathStr.back() == '\n' || pathStr.back() == ' ')) {
      pathStr.pop_back();
    }

    return std::filesystem::path(pathStr);
  }

  return std::nullopt;
}

namespace {

// Copies the selected capture config file next to the target when
// `configuration` is null, and writes `configuration` there otherwise.
void LaunchCaptureTarget(const Configuration* configuration) {
  auto& context = BaseContext::GetBaseInstance();
  const auto status = context.SetStatusMessage("Capturing stream...");
  const auto preparationFailed = [&] {
    context.AppendStatusMessage(status, "setup failed. See the application log.");
    EventBus::GetInstance().publish<AppEvent>(AppEvent::Type::ShowAppLog);
  };

  context.SetGITSLogText("");

  const std::map<Api, std::string> stringForApi = {{Api::UNKNOWN, Labels::NOT_AVAILABLE},
                                                   {Api::DIRECTX, Labels::API_NAME_SHORT_DX},
                                                   {Api::OPENGL, Labels::API_NAME_SHORT_GL},
                                                   {Api::VULKAN, Labels::API_NAME_SHORT_VK}};

  std::filesystem::path executablePath = context.GetPathSafe(Path::CAPTURE_TARGET);
  if (executablePath.empty()) {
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

  std::filesystem::path captureConfigPath =
      context.GetPathSafe(Path::CONFIG, gits::gui::GitsAction::CAPTURE);
  if (configuration == nullptr) {
    if (captureConfigPath.empty()) {
      LOG_ERROR << "No config for capture was selected";
      preparationFailed();
      return;
    }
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

  LOG_INFO << "Copying recorder files for capture for API: "
           << stringForApi.at(context.SelectedApiForCapture);
  std::unordered_map<std::string, std::string> environmentOverrides;
#ifdef _WIN32
  if (!CopyRecorderFiles(gitsBasePath, executablePath.parent_path(),
                         context.SelectedApiForCapture)) {
    preparationFailed();

    return;
  }
#else
  const auto recorderDirectory =
      GetRecorderDirectoryPath(gitsBasePath, context.SelectedApiForCapture);
  if (!recorderDirectory.has_value()) {
    preparationFailed();

    return;
  }

  std::string libraryPath = recorderDirectory.value().string();
  const char* currentLibraryPath = std::getenv(steam_names::LD_LIBRARY_PATH_ENVIRONMENT);
  if (currentLibraryPath != nullptr && currentLibraryPath[0] != '\0') {
    libraryPath += ":" + std::string(currentLibraryPath);
  }
  environmentOverrides.emplace(steam_names::LD_LIBRARY_PATH_ENVIRONMENT, std::move(libraryPath));
  LOG_INFO << "Using recorder directory via LD_LIBRARY_PATH: "
           << recorderDirectory.value().string();
#endif

#ifdef _WIN32
  const auto targetConfigPath =
      executablePath.parent_path() / filesystem_names::RECORDER_CONFIG_FILENAME;
#else
  const auto targetConfigPath =
      recorderDirectory.value() / filesystem_names::RECORDER_CONFIG_FILENAME;
#endif
  if (configuration == nullptr) {
    LOG_INFO << "Copying config file for capture";
    if (!FileActions::CopyFileSafe(captureConfigPath, targetConfigPath)) {
      // Recorder needs the hardcoded config name
      preparationFailed();

      return;
    }
  } else {
    LOG_INFO << "Writing in-memory config for capture to: " << targetConfigPath;
    if (!Configurator::Save(targetConfigPath, *configuration)) {
      LOG_ERROR << "Failed to write in-memory config for capture to: " << targetConfigPath;
      preparationFailed();
      return;
    }
  }

  ActionEvent event;
  event.EventType = ActionEvent::Type::Capture;
  event.ActionState = ActionEvent::State::Started;
  EventBus::GetInstance().publish(event);
  FileActions::LaunchExecutableThreadCallbackOnExit(
      executablePath, context.CLIArguments, executablePath.parent_path(), nullptr, nullptr, nullptr,
      [&context, status](bool success) {
        context.AppendStatusMessage(status, success ? "done." : "failed.");
        ActionEvent event;
        event.ActionResult =
            success ? ActionEvent::Result::RESULT_SUCCESS : ActionEvent::Result::RESULT_FAILURE;
        event.EventType = ActionEvent::Type::Capture;
        event.ActionState = ActionEvent::State::Ended;
        EventBus::GetInstance().publish(event);
      },
      environmentOverrides);
}

} // namespace

void CaptureStream(bool useInMemoryConfig) {
  if (useInMemoryConfig) {
    CaptureStream(BaseContext::GetBaseInstance()
                      .ConfigurationForAction(GitsAction::CAPTURE)
                      .ModifiedGitsConfiguration);
  } else {
    LaunchCaptureTarget(nullptr);
  }
}

void CaptureStream(const Configuration& configuration) {
  LaunchCaptureTarget(&configuration);
}

std::vector<std::string> GetRecorderFilesForApi(Api api) {
  auto& context = BaseContext::GetBaseInstance();
  std::filesystem::path gitsBasePath = context.GetPathSafe(Path::GITS_BASE);
  if (gitsBasePath.empty()) {
    LOG_ERROR << "No GITS base path for capture was selected";
    EventBus::GetInstance().publish<AppEvent>(AppEvent::Type::ShowAppLog);

    return std::vector<std::string>();
  }

  const auto recorderDirectory = GetRecorderDirectoryPath(gitsBasePath, api);
  if (!recorderDirectory.has_value()) {
    return std::vector<std::string>();
  }

  std::vector<std::string> filenames;
  try {
    for (const auto& entry : std::filesystem::directory_iterator(recorderDirectory.value())) {
      filenames.push_back(entry.path().filename().string());
    }
  } catch (const std::filesystem::filesystem_error& ex) {
    LOG_ERROR << "Encountered file system error: " << ex.what() << std::endl;
    return std::vector<std::string>();
  }

  return filenames;
}

bool CleanupRecorderFiles(Api api, gui::CaptureCleanupOptions cleanupSelections) {
  auto& context = BaseContext::GetBaseInstance();
  if (context.SelectedApiForCapture == Api::UNKNOWN) {
    LOG_ERROR << "Couldn't perform cleanup. No capture API was selected.";
    return false;
  }

  // Steam captures use the installed Vulkan layer in place. No recorder files are copied and the
  // temporary config is restored when the capture ends, so only the log is left to clean.
  const bool steamCapture = context.SelectedCaptureTargetType == CaptureTargetType::STEAM_APP;

  std::filesystem::path targetDirectory =
      steamCapture ? GetRecorderLogDirectory()
                   : context.GetPathSafe(Path::CAPTURE_TARGET).parent_path();
  if (targetDirectory.empty()) {
    LOG_ERROR << "Couldn't perform cleanup. No target directory was selected.";
    return false;
  }

  if (!std::filesystem::exists(targetDirectory)) {
    LOG_ERROR << "Couldn't perform cleanup. Target directory doesn't exist.";
    return false;
  }

  auto filesToRemove = steamCapture ? std::vector<std::string>()
                                    : GetRecorderFilesForApi(context.SelectedApiForCapture);

  if (!cleanupSelections.CleanRecorderFiles) {
    // Recorder files means files other than the config (DLLs etc.)
    std::erase_if(filesToRemove, [](const std::string& filename) {
      return filename != filesystem_names::RECORDER_CONFIG_FILENAME;
    });
  }

  if (!cleanupSelections.CleanRecorderConfig) {
    filesToRemove.erase(std::remove(filesToRemove.begin(), filesToRemove.end(),
                                    filesystem_names::RECORDER_CONFIG_FILENAME),
                        filesToRemove.end());
  }

  if (cleanupSelections.CleanRecorderLog) {
    // Since the recorder log filename will not appear in the initial list, we need to add it if user wants to delete it
    const auto latestLogPath = FindLatestRecorderLog(GetRecorderLogDirectory());
    if (!latestLogPath.empty() && std::filesystem::exists(latestLogPath)) {
      filesToRemove.push_back(latestLogPath.string());
    }
  }

  // Finally remove all appropriate files and directories from the target directory
  bool result = true;
  for (const auto& fileOrPath : filesToRemove) {
    std::filesystem::path fullPath = fileOrPath;
    if (!fullPath.is_absolute()) {
      fullPath = targetDirectory / fullPath;
    }
    try {
      if (std::filesystem::exists(fullPath)) {
        LOG_INFO << "Cleaning up: " << fullPath;
        std::filesystem::remove_all(fullPath);
      }
    } catch (const std::filesystem::filesystem_error& ex) {
      LOG_ERROR << "Failed to remove: " << fullPath << " - " << ex.what();
      result = false;
    }
  }

  return result;
}

void StartPostExitMonitoring(const std::filesystem::path& executablePath,
                             BaseContext::StatusId status,
                             bool success) {
  std::thread([executablePath, status, success]() {
    auto& context = BaseContext::GetBaseInstance();
    constexpr auto pollingInterval = std::chrono::milliseconds(500);
    constexpr auto quietPeriod = QUIET_PERIOD;

    LOG_INFO << Labels::LOG_CAPTURE_MONITORING_STARTED_PREFIX << executablePath.filename().string()
             << Labels::LOG_CAPTURE_MONITORING_STARTED_MIDDLE
             << std::chrono::duration_cast<std::chrono::seconds>(quietPeriod).count()
             << Labels::LOG_CAPTURE_MONITORING_STARTED_SUFFIX;

    bool matchingProcessObserved = false;
    std::chrono::steady_clock::time_point noProcessSince;
    context.CaptureInQuietPeriod = true;
    context.CaptureMonitoredPid = 0;
    context.CaptureQuietPeriodStartTick =
        std::chrono::steady_clock::now().time_since_epoch().count();

    while (true) {
      const auto matchingPid = FindMatchingProcessPid(executablePath);
      const bool isRunning = matchingPid.has_value();
      const auto now = std::chrono::steady_clock::now();

      if (isRunning) {
        context.CaptureMonitoredPid = matchingPid.value();
        context.CaptureInQuietPeriod = false;
        context.CaptureQuietPeriodStartTick = 0;
        if (noProcessSince != std::chrono::steady_clock::time_point()) {
          LOG_INFO << Labels::LOG_CAPTURE_MONITORING_DETECTED_AGAIN;
        } else if (!matchingProcessObserved) {
          LOG_INFO << Labels::LOG_CAPTURE_MONITORING_DETECTED_AFTER_EXIT;
        }
        matchingProcessObserved = true;
        noProcessSince = std::chrono::steady_clock::time_point();
      } else {
        context.CaptureMonitoredPid = 0;
        context.CaptureInQuietPeriod = true;
        if (noProcessSince == std::chrono::steady_clock::time_point()) {
          noProcessSince = now;
          context.CaptureQuietPeriodStartTick = now.time_since_epoch().count();
          LOG_INFO << Labels::LOG_CAPTURE_MONITORING_QUIET_PERIOD_STARTED;
        } else if (now - noProcessSince >= quietPeriod) {
          LOG_INFO << Labels::LOG_CAPTURE_MONITORING_FINALIZING;
          context.AppendStatusMessage(status, success ? "done." : "failed.");
          ActionEvent event;
          event.ActionResult =
              success ? ActionEvent::Result::RESULT_SUCCESS : ActionEvent::Result::RESULT_FAILURE;
          event.EventType = ActionEvent::Type::Capture;
          event.ActionState = ActionEvent::State::Ended;
          EventBus::GetInstance().publish(event);
          return;
        }
      }

      std::this_thread::sleep_for(pollingInterval);
    }
  }).detach();
}
} // namespace gits::gui::capture_actions
