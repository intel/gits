// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace gits::opencl {

class BlockingCallService;
class Layer;
class LogClErrorLayer;
class PluginService;
class SubcaptureLayer;
class TraceLayerGroup;

// Owns the layers of the player and the order in which the runners give them the commands.
class PlayerLayerManager {
public:
  PlayerLayerManager();
  ~PlayerLayerManager();
  PlayerLayerManager(const PlayerLayerManager&) = delete;
  PlayerLayerManager& operator=(const PlayerLayerManager&) = delete;

  // Throws for a subcapture the OpenCL commands of the stream cannot take part in.
  void LoadLayers(BlockingCallService& blockingCallService);
  // Ends the layers, after it logged the commands that failed only in the replay, and returns
  // their number. The lists of layers are empty afterwards.
  uint64_t Shutdown();

  const std::vector<Layer*>& GetPreLayers() const {
    return m_PreLayers;
  }
  const std::vector<Layer*>& GetPostLayers() const {
    return m_PostLayers;
  }
  // Null unless the player writes a subcapture.
  SubcaptureLayer* GetSubcaptureLayer() const {
    return m_SubcaptureLayer;
  }

private:
  // Owns `layer` and gives it the commands before the driver if `pre`, after it if `post`.
  void AddLayer(std::unique_ptr<Layer> layer, bool pre, bool post);

  std::vector<std::unique_ptr<Layer>> m_LayersOwner;
  std::vector<Layer*> m_PreLayers;
  std::vector<Layer*> m_PostLayers;
  LogClErrorLayer* m_LogClErrorLayer{}; // In m_LayersOwner.
  SubcaptureLayer* m_SubcaptureLayer{}; // In m_LayersOwner.
  std::unique_ptr<TraceLayerGroup> m_TraceLayerGroup;
  std::unique_ptr<PluginService> m_PluginService;
};

} // namespace gits::opencl
