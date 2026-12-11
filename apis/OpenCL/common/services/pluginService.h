// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "IPlugin.h"
#include "pluginDriver.h"

#include <filesystem>
#include <vector>

namespace gits::opencl {

struct PluginInfo {
  std::filesystem::path DllPath;
  void* Dll{};
  IPlugin* Impl{};
  DestroyPluginPtr DestroyPlugin{};

  void Free();
};

// Loads the plugins that Common.Player.Plugins or Common.Recorder.Plugins name from
// Plugins/OpenCL in the GITS installation: the library of a plugin is plugin.dll in the folder
// that has the name of the plugin. A plugin that is not named is not loaded, and no plugin
// needs a stream to work.
class PluginService {
public:
  PluginService() = default;
  ~PluginService();
  PluginService(const PluginService&) = delete;
  PluginService& operator=(const PluginService&) = delete;

  // `driver` is what the plugins may call; the service keeps a copy for as long as the plugins
  // live.
  void LoadPlugins(const PluginDriverFunctions& driver);
  const std::vector<PluginInfo>& GetPlugins() const {
    return m_Plugins;
  }

private:
  PluginDriverFunctions m_Driver;
  std::vector<PluginInfo> m_Plugins;
};

} // namespace gits::opencl
