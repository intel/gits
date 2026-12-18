// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "captureLayerManager.h"
#include "captureManager.h"
#include "configurator.h"
#include "pluginService.h"
#include "encoderLayerAuto.h"
#include "logVkErrorLayerAuto.h"
#include "hudLayer.h"

#include <algorithm>

namespace gits {
namespace vulkan {

void CaptureLayerManager::LoadLayers(CaptureManager& captureManager,
                                     stream::OrderingRecorder* recorder,
                                     PluginService& pluginService) {
  const auto& cfg = Configurator::Get();
  const auto& traceCfg = cfg.common.shared.trace;
  const auto& screenshotsCfg = cfg.common.shared.screenshots;

  auto enablePreLayer = [this](std::unique_ptr<Layer>& layer) {
    if (layer) {
      m_PreLayers.push_back(layer.get());
    }
  };

  auto enablePostLayer = [this](std::unique_ptr<Layer>& layer) {
    if (layer) {
      m_PostLayers.push_back(layer.get());
    }
  };

  auto retainLayer = [this](std::unique_ptr<Layer>&& layer) {
    if (layer) {
      m_LayersOwner.push_back(std::move(layer));
    }
  };

  // The order in which layers are used matters. Do not change it!

  std::unique_ptr<Layer> traceLayer;
  if (traceCfg.enabled) {
    m_TraceLayerGroup = std::make_unique<TraceLayerGroup>();
    traceLayer = m_TraceLayerGroup->GetTraceLayer();
  }

  ScreenshotsLayer* screenshotLayer = nullptr;
  if (screenshotsCfg.enabled) {
    m_ResourceDumpingLayerGroup =
        std::make_unique<ResourceDumpingLayerGroup>(captureManager.GetDispatchTablesHolder());
    m_ResourceDumpingLayerGroup->loadLayers();
    screenshotLayer = m_ResourceDumpingLayerGroup->getScreenshotLayer();
  }

  std::unique_ptr<Layer> encoderLayer;
  if (recorder != nullptr) {
    m_CaptureCustomizationLayerGroup = std::make_unique<CaptureCustomizationLayerGroup>(
        captureManager, *recorder, screenshotLayer);
    encoderLayer = std::make_unique<EncoderLayer>(*recorder);
  }

  if (m_CaptureCustomizationLayerGroup) {
    const auto& layers = m_CaptureCustomizationLayerGroup->GetPreLayers();
    m_PreLayers.insert(m_PreLayers.end(), layers.begin(), layers.end());
  }
  if (traceCfg.enabled && traceCfg.print.preCalls) {
    enablePreLayer(traceLayer);
  }
  if (screenshotsCfg.enabled) {
    m_PreLayers.push_back(screenshotLayer);
  }

  std::unique_ptr<Layer> hudLayer;
  if (Configurator::IsHudEnabledForApi(gits::ApiBool::VK)) {
    hudLayer = std::make_unique<HudLayer>(captureManager.GetDispatchTablesHolder());
    enablePreLayer(hudLayer);
    enablePostLayer(hudLayer);
  }

  std::unique_ptr<Layer> logVkErrorLayer = std::make_unique<LogVkErrorLayer>();
  enablePostLayer(logVkErrorLayer);
  if (m_CaptureCustomizationLayerGroup) {
    const auto& layers = m_CaptureCustomizationLayerGroup->GetPostLayers();
    m_PostLayers.insert(m_PostLayers.end(), layers.begin(), layers.end());
  }
  if (traceCfg.enabled && traceCfg.print.postCalls) {
    enablePostLayer(traceLayer);
  }
  if (screenshotsCfg.enabled) {
    m_PostLayers.push_back(screenshotLayer);
  }

  // The encoder must run before post-encoder capture layers.
  // i.e. VirtualSwapchainCaptureLayer needs to be placed after the encoder layer.
  enablePostLayer(encoderLayer);

  const Layer* errorLogLayer = logVkErrorLayer.get();
  retainLayer(std::move(logVkErrorLayer));
  retainLayer(std::move(traceLayer));
  retainLayer(std::move(hudLayer));
  retainLayer(std::move(encoderLayer));

  for (const auto& plugin : pluginService.GetPlugins()) {
    Layer* layer = static_cast<Layer*>(plugin.Impl->getImpl());
    if (layer) {
      m_PreLayers.push_back(layer);
      m_PostLayers.push_back(layer);
    }
  }

  const auto needsCalls = [errorLogLayer](const Layer* layer) { return layer != errorLogLayer; };
  m_WrapsCalls =
      std::ranges::any_of(m_PreLayers, needsCalls) || std::ranges::any_of(m_PostLayers, needsCalls);
  const auto readsHandleKeys = [errorLogLayer](const Layer* layer) {
    return layer != errorLogLayer && layer->UsesHandleKeys();
  };
  m_MapsHandles = recorder != nullptr || std::ranges::any_of(m_PreLayers, readsHandleKeys) ||
                  std::ranges::any_of(m_PostLayers, readsHandleKeys);
  // LogVkErrorLayer prints the key of a failed command only if the command has one.
  const auto readsCommandKeys = [errorLogLayer](const Layer* layer) {
    return layer != errorLogLayer && layer->UsesCommandKeys();
  };
  m_CreatesCommandKeys = recorder != nullptr ||
                         std::ranges::any_of(m_PreLayers, readsCommandKeys) ||
                         std::ranges::any_of(m_PostLayers, readsCommandKeys);
}

void CaptureLayerManager::Shutdown() {
  m_PreLayers.clear();
  m_PostLayers.clear();
  m_LayersOwner.clear();
  m_CaptureCustomizationLayerGroup.reset();
  m_ResourceDumpingLayerGroup.reset();
  m_TraceLayerGroup.reset();
}

} // namespace vulkan
} // namespace gits
