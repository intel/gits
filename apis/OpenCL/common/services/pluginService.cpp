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

#ifdef _WIN32
#include <windows.h>
#else
#include <dlfcn.h>
#endif

#include <algorithm>
#include <cctype>
#include <string>
#include <system_error>
#include <unordered_set>
#include <vector>

namespace gits::opencl {

namespace {

#ifdef _WIN32
constexpr const char* PLUGIN_FILE_NAME = "plugin.dll";

void* OpenLibrary(const std::filesystem::path& path) {
  return LoadLibraryW(path.c_str());
}

void* FindSymbol(void* module, const char* name) {
  return reinterpret_cast<void*>(GetProcAddress(static_cast<HMODULE>(module), name));
}

void CloseLibrary(void* module) {
  FreeLibrary(static_cast<HMODULE>(module));
}

std::filesystem::path ExecutablePath() {
  std::vector<wchar_t> moduleFilename(MAX_PATH + 1, 0);
  GetModuleFileNameW(nullptr, moduleFilename.data(), static_cast<DWORD>(moduleFilename.size()));
  return std::filesystem::absolute(moduleFilename.data());
}
#else
constexpr const char* PLUGIN_FILE_NAME = "plugin.so";

void* OpenLibrary(const std::filesystem::path& path) {
  void* module = dlopen(path.c_str(), RTLD_NOW | RTLD_LOCAL);
  if (module == nullptr) {
    LOG_ERROR << "PluginService - " << dlerror();
  }
  return module;
}

void* FindSymbol(void* module, const char* name) {
  return dlsym(module, name);
}

void CloseLibrary(void* module) {
  dlclose(module);
}

std::filesystem::path ExecutablePath() {
  std::error_code error;
  return std::filesystem::read_symlink("/proc/self/exe", error);
}
#endif

std::string ToLowerCase(std::string str) {
  std::transform(str.begin(), str.end(), str.begin(),
                 [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return str;
}

bool IsDirectory(const std::filesystem::path& path) {
  std::error_code error;
  return std::filesystem::is_directory(path, error);
}

// The recorder runs inside the application's process, so its plugins are found relative to
// the recorder installation rather than to the executable. The player can run from a copy
// outside the installation, so it falls back to the recorder installation too.
std::filesystem::path FindPluginsPath(const Configuration& cfg) {
  const auto& installPath = cfg.common.recorder.installPath;
  const auto installPluginsPath =
      std::filesystem::absolute(installPath.parent_path() / "Plugins" / "OpenCL");
  if (Configurator::IsRecorder()) {
    return installPluginsPath;
  }
  const auto exePath = ExecutablePath();
  const auto exePluginsPath = exePath.parent_path() / "Plugins" / "OpenCL";
  if (IsDirectory(exePluginsPath)) {
    return exePluginsPath;
  }
  if (!installPath.empty() && IsDirectory(installPluginsPath)) {
    return installPluginsPath;
  }
  return exePath.parent_path().parent_path() / "Plugins" / "OpenCL";
}

} // namespace

void PluginInfo::Free() {
  if (DestroyPlugin) {
    DestroyPlugin();
    DestroyPlugin = nullptr;
  }
  Impl = nullptr;
  if (Dll) {
    CloseLibrary(Dll);
    Dll = nullptr;
  }
}

PluginService::~PluginService() {
  for (auto& plugin : m_Plugins) {
    plugin.Free();
  }
}

void PluginService::LoadPlugins(const PluginDriverFunctions& driver) {
  m_Driver = driver;
  auto& cfg = Configurator::Get();
  const auto& pluginNames =
      Configurator::IsPlayer() ? cfg.common.player.plugins : cfg.common.recorder.plugins;
  if (pluginNames.empty()) {
    return;
  }

  // The option is shared by all backends, so a name that is not an OpenCL plugin is not an
  // error when there are no OpenCL plugins at all.
  const auto pluginsPath = FindPluginsPath(cfg);
  if (!IsDirectory(pluginsPath)) {
    LOG_DEBUG << "PluginService - No OpenCL plugins in: " << pluginsPath.string();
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

    plugin.Dll = OpenLibrary(plugin.DllPath);
    if (!plugin.Dll) {
      LOG_ERROR << "PluginService - Failed to load plugin library: " << plugin.DllPath;
      continue;
    }

    auto createPlugin = reinterpret_cast<CreatePluginPtr>(FindSymbol(plugin.Dll, "createPlugin"));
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
    context.clDriver = &m_Driver;
    context.isPlayer = Configurator::IsPlayer();

    plugin.DestroyPlugin =
        reinterpret_cast<DestroyPluginPtr>(FindSymbol(plugin.Dll, "destroyPlugin"));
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
    LOG_WARNING << "PluginService - No OpenCL plugin '" << notFound << "' in "
                << pluginsPath.string();
  }
}

} // namespace gits::opencl
