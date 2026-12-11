// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "playerLayerManager.h"

#include "analyzerLayerAuto.h"
#include "analyzerResults.h"
#include "configurator.h"
#include "externalHandleLayer.h"
#include "layerAuto.h"
#include "log.h"
#include "glDispatchAuto.h"
#include "pluginService.h"
#include "recordingLayerAuto.h"
#include "renderTargetsDumpLayer.h"
#include "replayCustomizationLayer.h"
#include "screenshotsLayer.h"
#include "stateTrackingLayer.h"
#include "subcaptureLayer.h"
#include "threadContextService.h"
#include "traceLayerAuto.h"
#include "traceLayerGroup.h"

namespace gits::opengl {

PlayerLayerManager::PlayerLayerManager() = default;

PlayerLayerManager::~PlayerLayerManager() {
  // Destroyed during process exit, after the plugin DLLs were detached and destroyed their
  // plugins, so unloading them here would destroy them twice.
  (void)m_PluginService.release();
}

void PlayerLayerManager::LoadLayers() {
  m_TraceLayerGroup = std::make_unique<TraceLayerGroup>();
  Layer* traceLayer = nullptr;
  if (m_TraceLayerGroup->TracesPreCalls() || m_TraceLayerGroup->TracesPostCalls()) {
    auto layer = m_TraceLayerGroup->CreateLayer();
    traceLayer = layer.get();
    m_LayersOwner.push_back(std::move(layer));
  }
  if (m_TraceLayerGroup->TracesPreCalls()) {
    m_PreLayers.push_back(traceLayer);
  }
  if (m_TraceLayerGroup->TracesPostCalls()) {
    m_PostLayers.push_back(traceLayer);
  }

  auto replayCustomizationLayer = std::make_unique<ReplayCustomizationLayer>();
  m_PreLayers.push_back(replayCustomizationLayer.get());

  std::unique_ptr<AnalyzerLayer> analyzerLayer;
  std::unique_ptr<SubcaptureLayer> subcaptureLayer;
  std::unique_ptr<RecordingLayer> recordingLayer;
  const auto& subcaptureCfg = Configurator::Get().common.player.subcapture;
  const std::string frames = stream::SubcaptureSession::Frames();
  const bool subcapture = subcaptureCfg.enabled && !frames.empty();
  // A subcapture first runs an analysis pass, which writes no stream, as on DirectX and Vulkan.
  // Optimize only decides whether the recording pass restores just the objects the analysis
  // found or every live object.
  if (subcapture && AnalyzerResults::NeedsAnalysis()) {
    analyzerLayer = std::make_unique<AnalyzerLayer>(SubcaptureRange(frames));
    m_PreLayers.push_back(analyzerLayer.get());
    LOG_INFO << "Subcapture: analysis pass, run again to record the subcapture";
  } else if (subcapture) {
    subcaptureLayer = std::make_unique<SubcaptureLayer>(SubcaptureRange(frames));
    StateTrackingService* stateTracking = subcaptureLayer->GetRange().StartFrame() > 1
                                              ? &subcaptureLayer->GetStateTracking()
                                              : nullptr;
    recordingLayer = std::make_unique<RecordingLayer>(subcaptureLayer->GetRecorder(),
                                                      subcaptureLayer->GetRange(), stateTracking);
    m_PreLayers.push_back(subcaptureLayer.get());
    m_PreLayers.push_back(recordingLayer.get());
  }

  // The first Post layer, so that the post-call trace shows the recorded import as well.
  auto externalHandleLayer = std::make_unique<ExternalHandleLayer>();
  m_PostLayers.insert(m_PostLayers.begin(), externalHandleLayer.get());

  auto threadContextLayer = std::make_unique<ThreadContextLayer>();
  m_PostLayers.push_back(threadContextLayer.get());
  m_LayersOwner.push_back(std::move(threadContextLayer));

  m_PostLayers.push_back(replayCustomizationLayer.get());
  m_LayersOwner.push_back(std::move(replayCustomizationLayer));

  const auto& config = Configurator::Get().common;
  if (config.shared.screenshots.enabled || !config.player.captureFrames.empty()) {
    auto screenshotsLayer = std::make_unique<ScreenshotsLayer>();
    m_PreLayers.push_back(screenshotsLayer.get());
    m_PostLayers.push_back(screenshotsLayer.get());
    m_LayersOwner.push_back(std::move(screenshotsLayer));
  }

  const auto& renderTargets = Configurator::Get().opengl.player.renderTargetsDump;
  if (renderTargets.enabled) {
    auto dumpLayer =
        std::make_unique<RenderTargetsDumpLayer>(renderTargets.frames, renderTargets.draws);
    m_PreLayers.push_back(dumpLayer.get());
    m_PostLayers.push_back(dumpLayer.get());
    m_LayersOwner.push_back(std::move(dumpLayer));
  }

  if (analyzerLayer) {
    m_PostLayers.push_back(analyzerLayer.get());
    m_LayersOwner.push_back(std::move(analyzerLayer));
  }

  // State is tracked before SubcaptureLayer restores it at the end of the frame before the
  // range, and RecordingLayer writes the frame end after SubcaptureLayer has advanced the frame.
  if (subcaptureLayer) {
    if (subcaptureLayer->GetRange().StartFrame() > 1) {
      auto stateTrackingLayer = std::make_unique<StateTrackingLayer>(
          subcaptureLayer->GetStateTracking(), subcaptureLayer->GetRecorder(),
          subcaptureLayer->GetAnalysis(), subcaptureLayer->GetRange());
      m_PreLayers.push_back(stateTrackingLayer.get());
      m_PostLayers.push_back(stateTrackingLayer.get());
      m_LayersOwner.push_back(std::move(stateTrackingLayer));
    }
    m_PostLayers.push_back(subcaptureLayer.get());
    m_PostLayers.push_back(recordingLayer.get());
    m_LayersOwner.push_back(std::move(recordingLayer));
    m_LayersOwner.push_back(std::move(subcaptureLayer));
  }

  m_PluginService = std::make_unique<PluginService>(&GetRealFunction);
  m_PluginService->LoadPlugins();
  for (const auto& plugin : m_PluginService->GetPlugins()) {
    Layer* layer = static_cast<Layer*>(plugin.Impl->getImpl());
    if (layer) {
      m_PreLayers.push_back(layer);
      m_PostLayers.push_back(layer);
    }
  }

  m_PreLayers.push_back(externalHandleLayer.get());
  m_LayersOwner.push_back(std::move(externalHandleLayer));
}

void PlayerLayerManager::Shutdown() {
  // Raw pointers are views into m_LayersOwner and must be invalidated before ownership ends.
  m_PreLayers.clear();
  m_PostLayers.clear();
  m_LayersOwner.clear();
  m_TraceLayerGroup.reset();
}

} // namespace gits::opengl
