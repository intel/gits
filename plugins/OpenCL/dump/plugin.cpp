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

#include <algorithm>
#include <cctype>
#include <chrono>
#include <filesystem>
#include <memory>
#include <stdexcept>
#include <vector>

namespace gits::opencl {

class DumpPlugin : public IPlugin {
public:
  DumpPlugin(IPluginContext context, const char* pluginPath)
      : IPlugin(context, pluginPath), m_Context(context), m_PluginPath(pluginPath) {}
  ~DumpPlugin() override {
    if (m_Context.msgBus) {
      for (const unsigned id : m_SubscriptionIds) {
        m_Context.msgBus->unsubscribe(id);
      }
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
      if (!m_Context.isPlayer) {
        const auto& dumpPath = m_Context.config->common.recorder.dumpPath;
        dumpConfig.Output = (dumpPath / dumpConfig.Output).string();
      }
      dumpConfig.Kernels = config["Kernels"].as<std::string>();
      dumpConfig.Reads = config["Reads"].as<bool>();
      dumpConfig.OmitReadOnly = config["OmitReadOnly"].as<bool>();
      dumpConfig.RawData = config["RawData"].as<bool>();
      if (config["MaxPendingBytes"]) {
        dumpConfig.MaxPendingBytes = config["MaxPendingBytes"].as<uint64_t>();
      }
      if (config["Images"]) {
        dumpConfig.Images = config["Images"].as<bool>();
      }
      if (config["ImageFormat"]) {
        std::string format = config["ImageFormat"].as<std::string>();
        std::transform(format.begin(), format.end(), format.begin(),
                       [](unsigned char c) { return static_cast<char>(std::toupper(c)); });
        if (format == "PNG") {
          dumpConfig.ImageFormat = ImageFileFormat::Png;
        } else if (format == "JPEG") {
          dumpConfig.ImageFormat = ImageFileFormat::Jpeg;
        } else {
          throw std::runtime_error("Dump - ImageFormat must be PNG or JPEG, not " + format);
        }
      }
      m_PluginLayer =
          std::make_unique<DumpLayer>(dumpConfig, *m_Context.clDriver, m_Context.isPlayer);
      if (m_Context.msgBus) {
        if (!m_Context.isPlayer) {
          // The recorder drops the commands made while it closes, before it saves the stream.
          // It closes when a plugin asks it to and at program exit.
          const auto stop = [this](Topic, const MessagePtr&) { m_PluginLayer->StopDumping(); };
          m_SubscriptionIds.push_back(
              m_Context.msgBus->subscribe({PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER}, stop));
          m_SubscriptionIds.push_back(
              m_Context.msgBus->subscribe({PUBLISHER_RECORDER, TOPIC_STREAM_SAVED}, stop));
        }
        // The reads of the last launches may still run when the process exits.
        const PublisherId publisher = m_Context.isPlayer ? PUBLISHER_PLAYER : PUBLISHER_RECORDER;
        m_SubscriptionIds.push_back(m_Context.msgBus->subscribe(
            {publisher, TOPIC_PROGRAM_EXIT},
            [this](Topic, const MessagePtr&) { m_PluginLayer->Drain(std::chrono::seconds(5)); }));
      }
    }
    return m_PluginLayer.get();
  }

private:
  IPluginContext m_Context;
  std::filesystem::path m_PluginPath;
  std::unique_ptr<DumpLayer> m_PluginLayer;
  std::vector<unsigned> m_SubscriptionIds;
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
