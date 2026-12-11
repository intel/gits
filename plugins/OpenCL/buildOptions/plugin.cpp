// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "IPlugin.h"
#include "buildOptionsLayer.h"
#include "log.h"
#include "configurationAuto.h"

#include "pluginUtils.h"

#include "yaml-cpp/yaml.h"

#include <filesystem>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>

namespace gits::opencl {

class BuildOptionsPlugin : public IPlugin {
public:
  BuildOptionsPlugin(IPluginContext context, const char* pluginPath)
      : IPlugin(context, pluginPath), m_Context(context), m_PluginPath(pluginPath) {}
  BuildOptionsPlugin(const BuildOptionsPlugin&) = delete;
  BuildOptionsPlugin& operator=(const BuildOptionsPlugin&) = delete;

  const char* getName() override {
    return "BuildOptions";
  }

  void* getImpl() override {
    if (!m_PluginLayer) {
      std::filesystem::path cfgPath = m_PluginPath.parent_path() / "config.yml";
      YAML::Node cfgYaml = gits::LoadPluginConfig(cfgPath, getName());
      if (!cfgYaml) {
        throw std::runtime_error("Config file did not load correctly");
      }
      if (m_Context.clDriver == nullptr) {
        throw std::runtime_error("The BuildOptions plugin works with the OpenCL backend only");
      }

      const YAML::Node config = cfgYaml["Config"];
      BuildOptionsConfig buildOptionsConfig{};
      buildOptionsConfig.Remove = config["Remove"].as<std::string>();
      buildOptionsConfig.Append = config["Append"].as<std::string>();
      buildOptionsConfig.Replace = config["Replace"].as<bool>();
      ReadCommands(config["Commands"].as<std::string>(), buildOptionsConfig);
      if (!m_Context.isPlayer) {
        LOG_WARNING << "BuildOptions - the plugin changes the options of the player only; the "
                       "recorder gives the driver those of the application";
        buildOptionsConfig = {};
      } else if (!m_Context.config->common.player.execute) {
        buildOptionsConfig = {};
      } else if (buildOptionsConfig.Remove.empty() && buildOptionsConfig.Append.empty() &&
                 !buildOptionsConfig.Replace) {
        LOG_WARNING << "BuildOptions - Remove, Append and Replace are not set; the plugin changes "
                       "no options";
      } else {
        LOG_INFO << "BuildOptions - the options of " << config["Commands"].as<std::string>()
                 << " are changed: Remove \"" << buildOptionsConfig.Remove << "\", Append \""
                 << buildOptionsConfig.Append << "\", Replace "
                 << (buildOptionsConfig.Replace ? "true" : "false");
      }
      m_PluginLayer = std::make_unique<BuildOptionsLayer>(buildOptionsConfig);
    }
    return m_PluginLayer.get();
  }

private:
  static void ReadCommands(const std::string& commands, BuildOptionsConfig& config) {
    config.Build = false;
    config.Compile = false;
    config.Link = false;
    std::istringstream words(commands);
    for (std::string word; words >> word;) {
      if (word == "clBuildProgram") {
        config.Build = true;
      } else if (word == "clCompileProgram") {
        config.Compile = true;
      } else if (word == "clLinkProgram") {
        config.Link = true;
      } else {
        throw std::runtime_error("BuildOptions - Commands names '" + word +
                                 "', which is not clBuildProgram, clCompileProgram or "
                                 "clLinkProgram");
      }
    }
  }

  IPluginContext m_Context;
  std::filesystem::path m_PluginPath;
  std::unique_ptr<BuildOptionsLayer> m_PluginLayer;
};

} // namespace gits::opencl

namespace {

std::unique_ptr<gits::opencl::BuildOptionsPlugin> g_Plugin;

} // namespace

GITS_PLUGIN_API IPlugin* createPlugin(IPluginContext context, const char* pluginPath) {
  gits::log::Initialize(context.config->common.shared.thresholdLogLevel, context.logAppender);
  if (!g_Plugin) {
    g_Plugin = std::make_unique<gits::opencl::BuildOptionsPlugin>(context, pluginPath);
  }
  return g_Plugin.get();
}

GITS_PLUGIN_API void destroyPlugin() {
  g_Plugin.reset();
}
