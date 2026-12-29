// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "messageBus.h"

#include <cstdint>
#include <memory>
#include <vector>

namespace gits::levelzero {

class Layer;
class LogZeErrorLayer;
class PluginService;
class SubcaptureLayer;
class TraceLayer;
class TraceLayerGroup;

// What the runners of the Level Zero commands share. The commands of a stream are decoded
// and go through the layers. When the player executes commands, the runners give them to
// the Level Zero loader of the system, which gives each to the driver of its objects.
class PlayerManager {
public:
  // Throws if the Level Zero loader cannot be loaded.
  static PlayerManager& Get();

  // Idempotent. Ends the layers; called when the player exits and by the destructor. When
  // the stream was played to its end and commands failed only in the replay, the handler of
  // the exit throws once after it, so that the player exits with a failure.
  void Shutdown();

  // Whether the runners call the driver (Common.Player.Execute).
  bool ExecuteCommands() const {
    return m_ExecuteCommands;
  }

  const std::vector<Layer*>& GetPreLayers() const {
    return m_PreLayers;
  }
  const std::vector<Layer*>& GetPostLayers() const {
    return m_PostLayers;
  }

private:
  PlayerManager();
  ~PlayerManager();
  PlayerManager(const PlayerManager&) = delete;
  PlayerManager& operator=(const PlayerManager&) = delete;

  bool m_ExecuteCommands{false};
  std::unique_ptr<LogZeErrorLayer> m_LogZeErrorLayer;
  std::unique_ptr<TraceLayerGroup> m_TraceLayerGroup;
  std::unique_ptr<TraceLayer> m_TraceLayer;
  std::unique_ptr<PluginService> m_PluginService;
  std::unique_ptr<SubcaptureLayer> m_SubcaptureLayer;
  std::vector<Layer*> m_PreLayers;
  std::vector<Layer*> m_PostLayers;
  bool m_Shutdown{false};
  // Whether the stream was played to its end.
  bool m_StreamEnded{false};
  // The commands that failed only in the replay, once the layers ended.
  uint64_t m_ReplayFailures{};
  bool m_ReplayFailuresReported{false};

  // Unsubscribes the handlers of the manager from the message bus when destroyed.
  class Subscriptions {
  public:
    Subscriptions() = default;
    ~Subscriptions();
    Subscriptions(const Subscriptions&) = delete;
    Subscriptions& operator=(const Subscriptions&) = delete;

    void Add(Topic topic, SubscriberCb callback);

  private:
    std::vector<unsigned> m_Ids;
  };
  // The last member, so that no handler runs on the members once they are destroyed, also
  // when the constructor throws.
  Subscriptions m_Subscriptions;
};

} // namespace gits::levelzero
