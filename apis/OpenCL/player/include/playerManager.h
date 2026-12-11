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
};

} // namespace gits::opencl
