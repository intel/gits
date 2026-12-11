// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "IPlugin.h"
#include "dumpLayer.h"
#include "log.h"
#include "messageBus.h"
#include "configurationAuto.h"

#include "pluginUtils.h"

#include "yaml-cpp/yaml.h"

#include <chrono>
#include <filesystem>
#include <memory>
#include <stdexcept>

namespace gits::opencl {

class DumpPlugin : public IPlugin {
public:
  DumpPlugin(IPluginContext context, const char* pluginPath)
      : IPlugin(context, pluginPath), m_Context(context), m_PluginPath(pluginPath) {}
  ~DumpPlugin() override {
    if (m_PluginLayer && m_Context.msgBus) {
      m_Context.msgBus->unsubscribe(m_SubscriptionId);
    }
  }
  DumpPlugin(const DumpPlugin&) = delete;
  DumpPlugin& operator=(const DumpPlugin&) = delete;

  const char* getName() override {
    return "Dump";
  }

  void* getImpl() override {
    if (!m_PluginLayer) {
      std::filesystem::path cfgPath = m_PluginPath.parent_path() / "config.yml";
      YAML::Node cfgYaml = gits::LoadPluginConfig(cfgPath, getName());
      if (!cfgYaml) {
        throw std::runtime_error("Config file did not load correctly");
      }
      if (m_Context.clDriver == nullptr) {
        throw std::runtime_error("The Dump plugin works with the OpenCL backend only");
      }

      const YAML::Node config = cfgYaml["Config"];
      DumpConfig dumpConfig{};
      dumpConfig.Output = config["Output"].as<std::string>();
      dumpConfig.Kernels = config["Kernels"].as<std::string>();
      dumpConfig.Reads = config["Reads"].as<bool>();
      dumpConfig.OmitReadOnly = config["OmitReadOnly"].as<bool>();
      dumpConfig.RawData = config["RawData"].as<bool>();
      if (config["MaxPendingBytes"]) {
        dumpConfig.MaxPendingBytes = config["MaxPendingBytes"].as<uint64_t>();
      }
      m_PluginLayer =
          std::make_unique<DumpLayer>(dumpConfig, *m_Context.clDriver, m_Context.isPlayer);
      if (m_Context.msgBus) {
        // The reads of the last launches may still run when the process exits.
        const PublisherId publisher = m_Context.isPlayer ? PUBLISHER_PLAYER : PUBLISHER_RECORDER;
        m_SubscriptionId = m_Context.msgBus->subscribe(
            {publisher, TOPIC_PROGRAM_EXIT},
            [this](Topic, const MessagePtr&) { m_PluginLayer->Drain(std::chrono::seconds(5)); });
      }
    }
    return m_PluginLayer.get();
  }

private:
  IPluginContext m_Context;
  std::filesystem::path m_PluginPath;
  std::unique_ptr<DumpLayer> m_PluginLayer;
  unsigned m_SubscriptionId{};
};

} // namespace gits::opencl

namespace {

std::unique_ptr<gits::opencl::DumpPlugin> g_Plugin;

} // namespace

GITS_PLUGIN_API IPlugin* createPlugin(IPluginContext context, const char* pluginPath) {
  gits::log::Initialize(context.config->common.shared.thresholdLogLevel, context.logAppender);
  if (!g_Plugin) {
    g_Plugin = std::make_unique<gits::opencl::DumpPlugin>(context, pluginPath);
  }
  return g_Plugin.get();
}

GITS_PLUGIN_API void destroyPlugin() {
  g_Plugin.reset();
}
