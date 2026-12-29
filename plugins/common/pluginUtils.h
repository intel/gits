// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "messageBus.h"
#include "yaml-cpp/yaml.h"

#include <cstddef>
#include <filesystem>
#include <functional>
#include <string>
#include <vector>

namespace gits {
// Log message with LogLevel::TRACE
// The message to be also logged in the trace files if Common.Shared.Trace is enabled
template <typename... Args>
void logT(MessageBus* msgBus, Args&&... args) {
  GITS_ASSERT(msgBus != nullptr);
  msgBus->publish({PUBLISHER_PLUGIN, TOPIC_LOG},
                  std::make_shared<LogMessage>(LogLevel::TRACE, std::forward<Args>(args)...));
}

// Loads plugin config.yml and applies GITS_PLUGIN_<PLUGIN>_<KEY> environment overrides
// for scalar keys directly under Config.
YAML::Node LoadPluginConfig(const std::filesystem::path& configYamlPath,
                            const std::string& pluginName);

std::string FormatMemorySize(size_t bytes);

// Subscribes a plugin that writes its results once to the messages after which it writes them:
// the exit of the player, the saving of the stream by the recorder, or, when the recorder writes
// no stream, its close. While a stream is recorded, `stop` runs when the recorder starts to
// close, as a close request may not reach the plugin until after the recorder saved the stream.
// Unsubscribes when destroyed, so the member that holds it is declared after the members its
// callbacks use.
class ResultSubscriptions {
public:
  ResultSubscriptions(MessageBus& msgBus,
                      bool isCapture,
                      bool isRecording,
                      std::function<void()> write,
                      std::function<void()> stop);
  ~ResultSubscriptions();
  ResultSubscriptions(const ResultSubscriptions&) = delete;
  ResultSubscriptions& operator=(const ResultSubscriptions&) = delete;

private:
  MessageBus& m_MsgBus;
  std::vector<unsigned> m_Ids;
};
} // namespace gits
