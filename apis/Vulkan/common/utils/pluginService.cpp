// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "pluginService.h"
#include "configurator.h"
#include "dynamic_linker.h"
#include "gits.h"
#include "log.h"

#include <algorithm>
#include <cctype>
#include <unordered_set>

#if defined(_WIN32)
#include <windows.h>
#endif

namespace gits {
namespace vulkan {

namespace {
#if defined(_WIN32)
constexpr const char* PLUGIN_FILE_NAME = "plugin.dll";
#else
constexpr const char* PLUGIN_FILE_NAME = "plugin.so";
#endif

bool IsLibraryFile(const std::filesystem::path& path) {
#if defined(_WIN32)
  return path.extension() == ".dll";
#else
  // Libraries are often shipped under their versioned SONAME, such as libfoo.so.1.
  return path.extension() == ".so" || path.filename().string().find(".so.") != std::string::npos;
#endif
}
} // namespace

void PluginInfo::Free() {
  if (DestroyPlugin) {
    DestroyPlugin();
    DestroyPlugin = nullptr;
  }
  Impl = nullptr;
  if (Library) {
    dl::close_library(Library);
    Library = nullptr;
  }
  for (dl::SharedObject dep : Dependencies) {
    if (dep) {
      dl::close_library(dep);
    }
  }
  Dependencies.clear();
}

PluginService::~PluginService() {
  Shutdown();
}

void PluginService::Shutdown() {
  for (auto& plugin : m_Plugins) {
    plugin.Free();
  }
  m_Plugins.clear();
}

void PluginService::SetDispatchTablesHolder(DispatchTablesHolder* holder) {
  m_DispatchTablesHolder = holder;
}

void PluginService::SetVulkanDeviceDispatchTable(VkDeviceLevelDispatchTable* table) {
  m_VulkanDeviceDispatchTable = table;
}

void PluginService::SetVulkanInstanceDispatchTable(VkInstanceLevelDispatchTable* table) {
  m_VulkanInstanceDispatchTable = table;
}

void PluginService::SetVkDriverRewindPresentCountPtr(std::uint64_t* count) {
  m_VkDriverRewindPresentCountPtr = count;
}

void PluginService::LoadPlugins() {
  auto& cfg = Configurator::Get();
  const auto& pluginNames =
      Configurator::IsPlayer() ? cfg.common.player.plugins : cfg.common.recorder.plugins;
  if (pluginNames.empty()) {
    return;
  }

  const auto isValidPluginsPath = [](const std::filesystem::path& path) -> bool {
    return std::filesystem::exists(path) && std::filesystem::is_directory(path);
  };
  const auto toLowerCase = [](const std::string& str) -> std::string {
    auto lowerCaseStr = str;
    std::transform(lowerCaseStr.begin(), lowerCaseStr.end(), lowerCaseStr.begin(),
                   [](unsigned char c) { return std::tolower(c); });
    return lowerCaseStr;
  };

#if defined(_WIN32)
  std::vector<char> moduleFilename(MAX_PATH + 1, 0);
  GetModuleFileNameA(nullptr, moduleFilename.data(), static_cast<DWORD>(moduleFilename.size()));

  auto exePath = std::filesystem::absolute(moduleFilename.data());
#else
  std::error_code error;
  auto exePath = std::filesystem::read_symlink("/proc/self/exe", error);
#endif
  auto pluginsPath = std::filesystem::absolute(exePath.parent_path() / "Plugins" / "Vulkan");
  if (!isValidPluginsPath(pluginsPath)) {
    pluginsPath = std::filesystem::absolute(cfg.common.recorder.installPath.parent_path() /
                                            "Plugins" / "Vulkan");
  }
  if (!isValidPluginsPath(pluginsPath)) {
    pluginsPath =
        std::filesystem::absolute(exePath.parent_path().parent_path() / "Plugins" / "Vulkan");
  }

  if (isValidPluginsPath(pluginsPath)) {
    LOG_INFO << "PluginService - Loading plugins from: " << pluginsPath.string();
  } else {
    LOG_ERROR << "PluginService - Plugin directory does not exist! Expected:"
              << pluginsPath.string();
    LOG_ERROR << "PluginService - Will not load any plugin...";
    return;
  }

  std::unordered_set<std::string> pluginsToEnable;
  for (const auto& pluginName : pluginNames) {
    pluginsToEnable.insert(toLowerCase(pluginName));
  }

  for (const auto& entry : std::filesystem::directory_iterator(pluginsPath)) {
    if (!entry.is_directory()) {
      continue;
    }

    auto pluginLibraryPath = entry.path() / PLUGIN_FILE_NAME;
    if (!std::filesystem::exists(pluginLibraryPath) ||
        !std::filesystem::is_regular_file(pluginLibraryPath)) {
      LOG_ERROR << "PluginService - Can't find: " << pluginLibraryPath
                << ". The plugin will not load";
      continue;
    }

    PluginInfo plugin = {};
    plugin.LibraryPath = std::move(pluginLibraryPath);

    auto dependenciesPath = entry.path() / "dependencies";
    if (std::filesystem::exists(dependenciesPath)) {
      for (const auto& dependency : std::filesystem::directory_iterator(dependenciesPath)) {
        if (!dependency.is_regular_file() || !IsLibraryFile(dependency.path())) {
          continue;
        }
        auto dependencyLibrary = dl::open_library(dependency.path().string().c_str());
        if (!dependencyLibrary) {
          LOG_ERROR << "PluginService - Failed to load dependency library: " << dependency.path()
                    << " (" << dl::last_error() << ")";
          continue;
        }
        plugin.Dependencies.push_back(dependencyLibrary);
      }
    }

    auto library = dl::open_library(plugin.LibraryPath.string().c_str());
    if (!library) {
      LOG_ERROR << "PluginService - Failed to load plugin library: " << plugin.LibraryPath << " ("
                << dl::last_error() << ")";
      plugin.Free();
      continue;
    }
    plugin.Library = library;

    auto createPlugin = reinterpret_cast<CreatePluginPtr>(dl::load_symbol(library, "createPlugin"));
    if (!createPlugin) {
      LOG_ERROR << "PluginService - Failed to locate the 'createPlugin' function in: "
                << plugin.LibraryPath;
      plugin.Free();
      continue;
    }

    IPluginContext pluginContext{};
    pluginContext.gits = &CGits::Instance();
    pluginContext.msgBus = &gits::MessageBus::get();
    pluginContext.config = &cfg;
    pluginContext.logAppender = plog::get();
    pluginContext.vkDeviceDispatchTable = &m_VulkanDeviceDispatchTable;
    pluginContext.vkInstanceDispatchTable = &m_VulkanInstanceDispatchTable;
    pluginContext.vkDriverRewindPresentCount = m_VkDriverRewindPresentCountPtr;
    pluginContext.vkDispatchTables = m_DispatchTablesHolder;

    plugin.DestroyPlugin =
        reinterpret_cast<DestroyPluginPtr>(dl::load_symbol(library, "destroyPlugin"));
    plugin.Impl = createPlugin(pluginContext, plugin.LibraryPath.string().c_str());
    if (!plugin.Impl) {
      LOG_ERROR << "PluginService - Could not create the plugin instance for: "
                << plugin.LibraryPath;
      plugin.Free();
      continue;
    }

    auto implName = plugin.Impl->getName();
    if (pluginsToEnable.count(toLowerCase(implName)) == 0) {
      LOG_DEBUG << "PluginService - Plugin '" << implName
                << "' found but not enabled in the GITS config file";
      plugin.Free();
      continue;
    }

    LOG_INFO << "PluginService - Loaded '" << implName << "' plugin";
    m_Plugins.emplace_back(std::move(plugin));
  }

  if (m_Plugins.size() != pluginNames.size()) {
    LOG_ERROR << "PluginService - Loaded " << m_Plugins.size() << " plugins out of "
              << pluginNames.size() << " requested";
    LOG_ERROR << "PluginService - Check the plugin names in the GITS config file";
  }
}

const std::vector<PluginInfo>& PluginService::GetPlugins() const {
  return m_Plugins;
}

} // namespace vulkan
} // namespace gits
