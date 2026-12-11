// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "playerLayerManager.h"

#include "layerAuto.h"
#include "makePluginDriver.h"
#include "pluginService.h"
#include "traceLayerAuto.h"
#include "traceLayerGroup.h"

namespace gits::opencl {

PlayerLayerManager::PlayerLayerManager() = default;

PlayerLayerManager::~PlayerLayerManager() {
  // Destroyed during process exit, after the plugin libraries were detached and destroyed
  // their plugins, so unloading them here would destroy them twice.
  (void)m_PluginService.release();
}

void PlayerLayerManager::LoadLayers() {
  m_TraceLayerGroup = std::make_unique<TraceLayerGroup>();
  const bool tracesPreCalls = m_TraceLayerGroup->TracesPreCalls();
  const bool tracesPostCalls = m_TraceLayerGroup->TracesPostCalls();
  if (tracesPreCalls || tracesPostCalls) {
    auto traceLayer = m_TraceLayerGroup->CreateLayer();
    if (tracesPreCalls) {
      m_PreLayers.push_back(traceLayer.get());
    }
    if (tracesPostCalls) {
      m_PostLayers.push_back(traceLayer.get());
    }
    m_LayersOwner.push_back(std::move(traceLayer));
  }

  m_PluginService = std::make_unique<PluginService>();
  m_PluginService->LoadPlugins(MakePluginDriverFunctions());
  for (const auto& plugin : m_PluginService->GetPlugins()) {
    if (Layer* layer = static_cast<Layer*>(plugin.Impl->getImpl())) {
      m_PreLayers.push_back(layer);
      m_PostLayers.push_back(layer);
    }
  }
}

void PlayerLayerManager::Shutdown() {
  // The lists point into m_LayersOwner.
  m_PreLayers.clear();
  m_PostLayers.clear();
  m_LayersOwner.clear();
  m_TraceLayerGroup.reset();
}

} // namespace gits::opencl
