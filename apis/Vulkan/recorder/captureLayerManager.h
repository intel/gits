// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "tools_lite.h"
#include "orderingRecorder.h"
#include "resourceDumpingLayerGroup.h"
#include "traceLayerGroup.h"
#include "captureCustomizationLayerGroup.h"

#include <vector>
#include <memory>

namespace gits {
namespace vulkan {

class CaptureManager;
class PluginService;

class CaptureLayerManager : public gits::noncopyable {
public:
  // `recorder` is null while recording is disabled; the capture layers are not loaded then.
  void LoadLayers(CaptureManager& captureManager,
                  stream::OrderingRecorder* recorder,
                  PluginService& pluginService);
  // Destroys dispatch-table consumers while CaptureManager still owns valid
  // tables. Idempotent and required before member destruction reverses order.
  void Shutdown();

  std::vector<Layer*>& GetPreLayers() {
    return m_PreLayers;
  }
  std::vector<Layer*>& GetPostLayers() {
    return m_PostLayers;
  }
  // False when no layer needs the calls but LogVkErrorLayer, so the application may call the
  // driver directly.
  bool WrapsCalls() const {
    return m_WrapsCalls;
  }
  // Whether the wrappers map handles to keys: while recording or when a layer reads the keys.
  bool MapsHandles() const {
    return m_MapsHandles;
  }
  // Whether the commands get keys: while recording or when a layer reads them.
  bool CreatesCommandKeys() const {
    return m_CreatesCommandKeys;
  }

private:
  bool m_WrapsCalls{};
  bool m_MapsHandles{};
  bool m_CreatesCommandKeys{};
  std::vector<Layer*> m_PreLayers;
  std::vector<Layer*> m_PostLayers;
  std::vector<std::unique_ptr<Layer>> m_LayersOwner;
  std::unique_ptr<CaptureCustomizationLayerGroup> m_CaptureCustomizationLayerGroup;
  std::unique_ptr<TraceLayerGroup> m_TraceLayerGroup;
  std::unique_ptr<ResourceDumpingLayerGroup> m_ResourceDumpingLayerGroup;
};

} // namespace vulkan
} // namespace gits
