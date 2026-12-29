// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "pluginService.h"

#include "configurator.h"
#include "gits.h"
#include "log.h"
#include "messageBus.h"

#include <windows.h>

#include <algorithm>
#include <cctype>
#include <string>
#include <system_error>
#include <unordered_set>
#include <vector>

namespace gits::levelzero {

namespace {

constexpr const char* PLUGIN_FILE_NAME = "plugin.dll";

std::filesystem::path ExecutablePath() {
  // A path may be longer than MAX_PATH, which GetModuleFileNameW cuts off without an error.
  constexpr size_t MAX_LENGTH = 32768;
  std::vector<wchar_t> moduleFilename(MAX_PATH + 1, 0);
  while (true) {
    const DWORD length = GetModuleFileNameW(nullptr, moduleFilename.data(),
                                            static_cast<DWORD>(moduleFilename.size()));
    if (length < moduleFilename.size() || moduleFilename.size() >= MAX_LENGTH) {
      break;
    }
    moduleFilename.assign(moduleFilename.size() * 2, 0);
  }
  return std::filesystem::absolute(moduleFilename.data());
}

std::string ToLowerCase(std::string str) {
  std::transform(str.begin(), str.end(), str.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return str;
}

bool IsDirectory(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::is_directory(path, error);
}

// Whether the plugin is one of another API, which the option for the plugins of all APIs names.
bool IsPluginOfOtherApi(const std::filesystem::path& pluginsPath, const std::string& name) {
  std::error_code error;
  for (const auto& api : std::filesystem::directory_iterator(pluginsPath.parent_path(), error)) {
    if (api.path() != pluginsPath && IsDirectory(api.path() / name)) {
      return true;
    }
  }
  return false;
}

// The recorder runs inside the application's process, so its plugins are found relative to
// the recorder installation rather than to the executable. The player can run from a copy
// outside the installation, so it falls back to the recorder installation too.
std::filesystem::path FindPluginsPath(const Configuration& cfg) {
  const auto& installPath = cfg.common.recorder.installPath;
  const auto installPluginsPath =
      std::filesystem::absolute(installPath.parent_path() / "Plugins" / "LevelZero");
  if (Configurator::IsRecorder()) {
    return installPluginsPath;
  }
  const auto exePath = ExecutablePath();
  const auto exePluginsPath = exePath.parent_path() / "Plugins" / "LevelZero";
  if (IsDirectory(exePluginsPath)) {
    return exePluginsPath;
  }
  if (!installPath.empty() && IsDirectory(installPluginsPath)) {
    return installPluginsPath;
  }
  return exePath.parent_path().parent_path() / "Plugins" / "LevelZero";
}

} // namespace

void PluginInfo::Free() {
  if (DestroyPlugin) {
    DestroyPlugin();
    DestroyPlugin = nullptr;
  }
  Impl = nullptr;
  if (Dll) {
    FreeLibrary(static_cast<HMODULE>(Dll));
    Dll = nullptr;
  }
}

PluginService::~PluginService() {
  for (auto& plugin : m_Plugins) {
    plugin.Free();
  }
}

void PluginService::LoadPlugins(const PluginDriverFunctions* driver) {
  auto& cfg = Configurator::Get();
  const auto& pluginNames =
      Configurator::IsPlayer() ? cfg.common.player.plugins : cfg.common.recorder.plugins;
  if (pluginNames.empty()) {
    return;
  }

  // The option is shared by all backends, so a name that is not a Level Zero plugin is not
  // an error when there are no Level Zero plugins at all.
  const auto pluginsPath = FindPluginsPath(cfg);
  if (!IsDirectory(pluginsPath)) {
    LOG_DEBUG << "PluginService - No Level Zero plugins in: " << pluginsPath.string();
    return;
  }

  std::unordered_set<std::string> pluginsToLoad;
  for (const auto& pluginName : pluginNames) {
    pluginsToLoad.insert(ToLowerCase(pluginName));
  }

  for (const auto& entry : std::filesystem::directory_iterator(pluginsPath)) {
    // The library of a plugin is opened only if the plugin was asked for.
    if (!entry.is_directory() ||
        pluginsToLoad.erase(ToLowerCase(entry.path().filename().string())) == 0) {
      continue;
    }

    PluginInfo plugin;
    plugin.DllPath = entry.path() / PLUGIN_FILE_NAME;
    if (!std::filesystem::is_regular_file(plugin.DllPath)) {
      LOG_ERROR << "PluginService - Can't find: " << plugin.DllPath << ". The plugin will not load";
      continue;
    }

    plugin.Dll = LoadLibraryW(plugin.DllPath.c_str());
    if (!plugin.Dll) {
      LOG_ERROR << "PluginService - Failed to load plugin library: " << plugin.DllPath;
      continue;
    }

    auto createPlugin = reinterpret_cast<CreatePluginPtr>(
        GetProcAddress(static_cast<HMODULE>(plugin.Dll), "createPlugin"));
    if (!createPlugin) {
      LOG_ERROR << "PluginService - Failed to locate the 'createPlugin' function in: "
                << plugin.DllPath;
      plugin.Free();
      continue;
    }

    IPluginContext context{};
    context.config = &cfg;
    context.gits = &CGits::Instance();
    context.msgBus = &MessageBus::get();
    context.logAppender = plog::get();
    context.isPlayer = Configurator::IsPlayer();
    context.zeDriver = driver;

    plugin.DestroyPlugin = reinterpret_cast<DestroyPluginPtr>(
        GetProcAddress(static_cast<HMODULE>(plugin.Dll), "destroyPlugin"));
    plugin.Impl = createPlugin(context, plugin.DllPath.string().c_str());
    if (!plugin.Impl) {
      LOG_ERROR << "PluginService - Could not create the plugin instance for: " << plugin.DllPath;
      plugin.Free();
      continue;
    }

    LOG_INFO << "PluginService - Loaded '" << plugin.Impl->getName() << "' plugin";
    m_Plugins.push_back(std::move(plugin));
  }

  for (const auto& notFound : pluginsToLoad) {
    if (IsPluginOfOtherApi(pluginsPath, notFound)) {
      LOG_DEBUG << "PluginService - '" << notFound << "' is not a Level Zero plugin";
      continue;
    }
    LOG_WARNING << "PluginService - No Level Zero plugin '" << notFound << "' in "
                << pluginsPath.string();
  }
}

} // namespace gits::levelzero
