// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "IPlugin.h"

#include <filesystem>
#include <vector>

namespace gits::levelzero {

struct PluginDriverFunctions;

struct PluginInfo {
  std::filesystem::path DllPath;
  void* Dll{};
  IPlugin* Impl{};
  DestroyPluginPtr DestroyPlugin{};

  void Free();
};

// Loads the plugins that Common.Player.Plugins or Common.Recorder.Plugins name from
// Plugins/LevelZero in the GITS installation: the library of a plugin is plugin.dll in the
// folder that has the name of the plugin. A plugin that is not named is not loaded. The layer
// of a plugin (IPlugin::getImpl) is a Layer of the Level Zero layer interface.
class PluginService {
public:
  PluginService() = default;
  ~PluginService();
  PluginService(const PluginService&) = delete;
  PluginService& operator=(const PluginService&) = delete;

  // `driver`, which the plugins keep, lives as long as the plugins.
  void LoadPlugins(const PluginDriverFunctions* driver);
  const std::vector<PluginInfo>& GetPlugins() const {
    return m_Plugins;
  }

private:
  std::vector<PluginInfo> m_Plugins;
};

} // namespace gits::levelzero
