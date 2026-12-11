// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "blockingCallService.h"
#include "hostMemoryService.h"
#include "messageBus.h"
#include "playerLayerManager.h"

#include <vector>

namespace gits::opencl {

class Layer;

// What the runners of the OpenCL commands share. The commands of a stream are decoded and
// go through the layers. When the player executes commands, the runners give them to the
// OpenCL library of the system, the ICD loader, which gives each to the driver of its
// objects.
class PlayerManager {
public:
  // Throws if the OpenCL library cannot be loaded.
  static PlayerManager& Get();

  // Idempotent. Finishes the pending calls and ends the layers; called when the player exits,
  // after the plugins, and by the destructor. The pending calls finish before the plugins.
  // When the stream was played to its end and commands failed only in the replay, the handler
  // of the exit throws once after it, so that the player exits with a failure.
  void Shutdown();

  // Whether the runners call the driver (Common.Player.Execute).
  bool ExecuteCommands() const {
    return m_ExecuteCommands;
  }

  HostMemoryService& GetHostMemoryService() {
    return m_HostMemoryService;
  }

  BlockingCallService& GetBlockingCallService() {
    return m_BlockingCallService;
  }

  const std::vector<Layer*>& GetPreLayers() const {
    return m_LayerManager.GetPreLayers();
  }
  const std::vector<Layer*>& GetPostLayers() const {
    return m_LayerManager.GetPostLayers();
  }
  SubcaptureLayer* GetSubcaptureLayer() const {
    return m_LayerManager.GetSubcaptureLayer();
  }

private:
  PlayerManager();
  ~PlayerManager();
  PlayerManager(const PlayerManager&) = delete;
  PlayerManager& operator=(const PlayerManager&) = delete;

  bool m_ExecuteCommands{false};
  HostMemoryService m_HostMemoryService;
  BlockingCallService m_BlockingCallService;
  PlayerLayerManager m_LayerManager;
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
  // The last member, so that no handler runs on the members once they are destroyed, also when
  // the constructor throws.
  Subscriptions m_Subscriptions;
};

} // namespace gits::opencl
