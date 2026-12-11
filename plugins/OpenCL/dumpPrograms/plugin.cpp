// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "IPlugin.h"
#include "dumpProgramsLayer.h"
#include "log.h"
#include "configurationAuto.h"

#include "pluginUtils.h"

#include "yaml-cpp/yaml.h"

#include <filesystem>
#include <memory>
#include <stdexcept>

namespace gits::opencl {

class DumpProgramsPlugin : public IPlugin {
public:
  DumpProgramsPlugin(IPluginContext context, const char* pluginPath)
      : IPlugin(context, pluginPath), m_Context(context), m_PluginPath(pluginPath) {}
  DumpProgramsPlugin(const DumpProgramsPlugin&) = delete;
  DumpProgramsPlugin& operator=(const DumpProgramsPlugin&) = delete;

  const char* getName() override {
    return "DumpPrograms";
  }

  void* getImpl() override {
    if (!m_PluginLayer) {
      std::filesystem::path cfgPath = m_PluginPath.parent_path() / "config.yml";
      YAML::Node cfgYaml = gits::LoadPluginConfig(cfgPath, getName());
      if (!cfgYaml) {
        throw std::runtime_error("Config file did not load correctly");
      }
      if (m_Context.clDriver == nullptr) {
        throw std::runtime_error("The DumpPrograms plugin works with the OpenCL backend only");
      }
      std::filesystem::path directory = cfgYaml["Config"]["OutputDir"].as<std::string>();
      if (!m_Context.isPlayer && directory.is_relative()) {
        directory = m_Context.config->common.recorder.dumpPath / directory;
      }
      LOG_INFO << "DumpPrograms - the programs are written to " << directory.string();
      m_PluginLayer = std::make_unique<DumpProgramsLayer>(directory);
    }
    return m_PluginLayer.get();
  }

private:
  IPluginContext m_Context;
  std::filesystem::path m_PluginPath;
  std::unique_ptr<DumpProgramsLayer> m_PluginLayer;
};

} // namespace gits::opencl

namespace {

std::unique_ptr<gits::opencl::DumpProgramsPlugin> g_Plugin;

} // namespace

GITS_PLUGIN_API IPlugin* createPlugin(IPluginContext context, const char* pluginPath) {
  gits::log::Initialize(context.config->common.shared.thresholdLogLevel, context.logAppender);
  if (!g_Plugin) {
    g_Plugin = std::make_unique<gits::opencl::DumpProgramsPlugin>(context, pluginPath);
  }
  return g_Plugin.get();
}

GITS_PLUGIN_API void destroyPlugin() {
  g_Plugin.reset();
}
