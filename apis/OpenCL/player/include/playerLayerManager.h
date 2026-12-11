// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <memory>
#include <vector>

namespace gits::opencl {

class Layer;
class LogClErrorLayer;
class PluginService;
class TraceLayerGroup;

// Owns the layers of the player and the order in which the runners give them the commands.
class PlayerLayerManager {
public:
  PlayerLayerManager();
  ~PlayerLayerManager();
  PlayerLayerManager(const PlayerLayerManager&) = delete;
  PlayerLayerManager& operator=(const PlayerLayerManager&) = delete;

  void LoadLayers();
  // Ends the layers, after it logged the commands that failed only in the replay. The lists
  // of layers are empty afterwards.
  void Shutdown();

  const std::vector<Layer*>& GetPreLayers() const {
    return m_PreLayers;
  }
  const std::vector<Layer*>& GetPostLayers() const {
    return m_PostLayers;
  }

private:
  std::vector<std::unique_ptr<Layer>> m_LayersOwner;
  std::vector<Layer*> m_PreLayers;
  std::vector<Layer*> m_PostLayers;
  LogClErrorLayer* m_LogClErrorLayer{}; // In m_LayersOwner.
  std::unique_ptr<TraceLayerGroup> m_TraceLayerGroup;
  std::unique_ptr<PluginService> m_PluginService;
};

} // namespace gits::opencl
