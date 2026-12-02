// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerGroup.h"

#include <memory>
#include <vector>

namespace gits {

namespace stream {

class OrderingRecorder;

} // namespace stream

namespace vulkan {

class CaptureManager;
class ScreenshotsLayer;

class CaptureCustomizationLayerGroup : public LayerGroup {
public:
  // screenshotsLayer is null when screenshots are disabled.
  CaptureCustomizationLayerGroup(CaptureManager& manager,
                                 stream::OrderingRecorder& recorder,
                                 ScreenshotsLayer* screenshotsLayer)
      : m_Manager(manager), m_Recorder(recorder), m_ScreenshotsLayer(screenshotsLayer) {
    loadLayers();
  }

  const std::vector<Layer*>& GetPreLayers() const {
    return m_PreLayers;
  }

  const std::vector<Layer*>& GetPostLayers() const {
    return m_PostLayers;
  }

private:
  void loadLayers() override;

  CaptureManager& m_Manager;
  stream::OrderingRecorder& m_Recorder;
  ScreenshotsLayer* m_ScreenshotsLayer{};
  std::vector<Layer*> m_PreLayers;
  std::vector<Layer*> m_PostLayers;
};

} // namespace vulkan
} // namespace gits
