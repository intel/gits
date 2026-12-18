// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "orderingRecorder.h"

#include <memory>
#include <vector>

namespace gits::opengl {

// Forward-declared, not #include "layerAuto.h": layerAuto.h pulls in glTypes.h, which conflicts
// with <windows.h>, and this header reaches recorder/unsupportedCommand.cpp, which needs
// <windows.h>, through captureManager.h.
class Layer;
class PluginService;

// Builds and owns the recorder's Pre and Post layers, with EncoderLayer last among the built-in
// Post layers, followed by the plugin layers. While recording is disabled, only the plugin layers
// are loaded. As a write observer, it gives the plugin layers that observe the stream each command
// written to it.
class CaptureLayerManager : public stream::WriteObserver {
public:
  // Defined in the .cpp file, as Layer is forward-declared and owned by unique_ptr.
  CaptureLayerManager();
  ~CaptureLayerManager();
  CaptureLayerManager(const CaptureLayerManager&) = delete;
  CaptureLayerManager& operator=(const CaptureLayerManager&) = delete;

  void LoadLayers();

  std::vector<Layer*>& GetPreLayers() {
    return m_PreLayers;
  }
  std::vector<Layer*>& GetPostLayers() {
    return m_PostLayers;
  }
  bool HasPluginLayers() const {
    return m_HasPluginLayers;
  }
  bool HasStreamObservers() const {
    return !m_StreamObservers.empty();
  }
  // See BuildsCommandArguments() in layerBase.h.
  bool BuildsCommandArguments() const {
    return m_BuildsCommandArguments;
  }
  void Written(const stream::CommandSerializer& serializer) override;

private:
  void LoadCaptureLayers();
  void LoadPluginLayers();

  std::unique_ptr<PluginService> m_PluginService;
  std::vector<std::unique_ptr<Layer>> m_LayersOwner;
  std::vector<Layer*> m_PreLayers;
  std::vector<Layer*> m_PostLayers;
  std::vector<Layer*> m_StreamObservers;
  bool m_HasPluginLayers{};
  bool m_BuildsCommandArguments{true};
};

} // namespace gits::opengl
