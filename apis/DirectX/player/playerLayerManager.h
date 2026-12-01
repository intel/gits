// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "traceLayerGroup.h"
#include "subcaptureLayerGroup.h"
#include "executionSerializationLayerGroup.h"
#include "frameLoopLayerGroup.h"
#include "commandListSplitLayerGroup.h"
#include "resourceDumpingLayerGroup.h"
#include "skipCallsLayerGroup.h"
#include "portabilityLayerGroup.h"
#include "addressPinningLayerGroup.h"
#include "pluginService.h"

#include <vector>
#include <memory>

namespace gits {
namespace DirectX {

class PlayerManager;

class PlayerLayerManager {
public:
  PlayerLayerManager();
  void LoadLayers(PlayerManager& playerManager, PluginService& pluginService);
  void Reset();

  std::vector<Layer*>& GetPreLayers() {
    return m_PreLayers;
  }
  std::vector<Layer*>& GetPostLayers() {
    return m_PostLayers;
  }

private:
  TraceLayerGroup m_TraceLayerGroup;
  SubcaptureLayerGroup m_SubcaptureLayerGroup;
  ExecutionSerializationLayerGroup m_ExecutionSerializationLayerGroup;
  FrameLoopLayerGroup m_FrameLoopLayerGroup;
  CommandListSplitLayerGroup m_CommandListSplitLayerGroup;
  ResourceDumpingLayerGroup m_ResourceDumpingLayerGroup;
  SkipCallsLayerGroup m_SkipCallsLayerGroup;
  PortabilityLayerGroup m_PortabilityLayerGroup;
  AddressPinningLayerGroup m_AddressPinningLayerGroup;

  std::vector<Layer*> m_PreLayers;
  std::vector<Layer*> m_PostLayers;
  std::vector<std::unique_ptr<Layer>> m_LayersOwner;
  bool m_SkipXess{};
};

} // namespace DirectX
} // namespace gits
