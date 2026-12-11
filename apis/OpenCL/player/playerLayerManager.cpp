// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "playerLayerManager.h"

#include "layerAuto.h"
#include "traceLayerAuto.h"
#include "traceLayerGroup.h"

namespace gits::opencl {

PlayerLayerManager::PlayerLayerManager() = default;

PlayerLayerManager::~PlayerLayerManager() = default;

void PlayerLayerManager::LoadLayers() {
  m_TraceLayerGroup = std::make_unique<TraceLayerGroup>();
  const bool tracesPreCalls = m_TraceLayerGroup->TracesPreCalls();
  const bool tracesPostCalls = m_TraceLayerGroup->TracesPostCalls();
  if (!tracesPreCalls && !tracesPostCalls) {
    return;
  }
  auto traceLayer = m_TraceLayerGroup->CreateLayer();
  if (tracesPreCalls) {
    m_PreLayers.push_back(traceLayer.get());
  }
  if (tracesPostCalls) {
    m_PostLayers.push_back(traceLayer.get());
  }
  m_LayersOwner.push_back(std::move(traceLayer));
}

void PlayerLayerManager::Shutdown() {
  // The lists point into m_LayersOwner.
  m_PreLayers.clear();
  m_PostLayers.clear();
  m_LayersOwner.clear();
  m_TraceLayerGroup.reset();
}

} // namespace gits::opencl
