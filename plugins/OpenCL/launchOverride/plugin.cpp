// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "IPlugin.h"
#include "launchOverrideLayer.h"
#include "log.h"
#include "configurationAuto.h"

#include "pluginUtils.h"

#include "yaml-cpp/yaml.h"

#include <filesystem>
#include <memory>
#include <stdexcept>

namespace gits::opencl {

class LaunchOverridePlugin : public IPlugin {
public:
  LaunchOverridePlugin(IPluginContext context, const char* pluginPath)
      : IPlugin(context, pluginPath), m_Context(context), m_PluginPath(pluginPath) {}
  LaunchOverridePlugin(const LaunchOverridePlugin&) = delete;
  LaunchOverridePlugin& operator=(const LaunchOverridePlugin&) = delete;

  const char* getName() override {
    return "LaunchOverride";
  }

  void* getImpl() override {
    if (!m_PluginLayer) {
      std::filesystem::path cfgPath = m_PluginPath.parent_path() / "config.yml";
      YAML::Node cfgYaml = gits::LoadPluginConfig(cfgPath, getName());
      if (!cfgYaml) {
        throw std::runtime_error("Config file did not load correctly");
      }
      if (m_Context.clDriver == nullptr) {
        throw std::runtime_error("The LaunchOverride plugin works with the OpenCL backend only");
      }

      const YAML::Node config = cfgYaml["Config"];
      LaunchOverrideConfig overrideConfig{};
      overrideConfig.SkipLaunches = config["SkipLaunches"].as<std::string>();
      overrideConfig.WorkSizeLaunches = config["WorkSizeLaunches"].as<std::string>();
      overrideConfig.GlobalWorkSize = config["GlobalWorkSize"].as<std::string>();
      overrideConfig.LocalWorkSize = config["LocalWorkSize"].as<std::string>();
      const bool execute = m_Context.isPlayer && m_Context.config->common.player.execute;
      if (!m_Context.isPlayer) {
        LOG_WARNING << "LaunchOverride - the plugin changes the launches of the player only; "
                       "the recorder gives the driver those of the application";
      } else if (execute) {
        LOG_INFO << "LaunchOverride - launches skipped: " << overrideConfig.SkipLaunches
                 << "; launches whose work sizes change: " << overrideConfig.WorkSizeLaunches
                 << " (global '" << overrideConfig.GlobalWorkSize << "', local '"
                 << overrideConfig.LocalWorkSize << "')";
      }
      try {
        m_PluginLayer =
            std::make_unique<LaunchOverrideLayer>(overrideConfig, *m_Context.clDriver, execute);
      } catch (const std::invalid_argument& error) {
        throw std::runtime_error(std::string("LaunchOverride - ") + error.what());
      }
    }
    return m_PluginLayer.get();
  }

private:
  IPluginContext m_Context;
  std::filesystem::path m_PluginPath;
  std::unique_ptr<LaunchOverrideLayer> m_PluginLayer;
};

} // namespace gits::opencl

namespace {

std::unique_ptr<gits::opencl::LaunchOverridePlugin> g_Plugin;

} // namespace

GITS_PLUGIN_API IPlugin* createPlugin(IPluginContext context, const char* pluginPath) {
  gits::log::Initialize(context.config->common.shared.thresholdLogLevel, context.logAppender);
  if (!g_Plugin) {
    g_Plugin = std::make_unique<gits::opencl::LaunchOverridePlugin>(context, pluginPath);
  }
  return g_Plugin.get();
}

GITS_PLUGIN_API void destroyPlugin() {
  g_Plugin.reset();
}
