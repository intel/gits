// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "playerLayerManager.h"

#include "blockingCallService.h"
#include "configurator.h"
#include "layerAuto.h"
#include "logClErrorLayer.h"
#include "makePluginDriver.h"
#include "pluginService.h"
#include "replayArguments.h"
#include "subcaptureLayer.h"
#include "subcaptureSession.h"
#include "traceLayerAuto.h"
#include "traceLayerGroup.h"

#include <optional>
#include <utility>
#include <vector>

namespace gits::opencl {

PlayerLayerManager::PlayerLayerManager() = default;

PlayerLayerManager::~PlayerLayerManager() {
  // Destroyed during process exit, after the plugin libraries were detached and destroyed
  // their plugins, so unloading them here would destroy them twice.
  (void)m_PluginService.release();
}

void PlayerLayerManager::LoadLayers(BlockingCallService& blockingCallService) {
  const auto& cfg = Configurator::Get();
  // Without the driver the commands keep the error codes of the recording.
  if (cfg.common.player.execute) {
    auto logClErrorLayer = std::make_unique<LogClErrorLayer>();
    m_LogClErrorLayer = logClErrorLayer.get();
    m_PreLayers.push_back(logClErrorLayer.get());
    m_PostLayers.push_back(logClErrorLayer.get());
    m_LayersOwner.push_back(std::move(logClErrorLayer));
  }

  const auto& subcapture = cfg.common.player.subcapture;
  const SubcaptureSettings settings{subcapture.enabled, subcapture.frames,
                                    subcapture.opencl.launches, cfg.common.player.execute,
                                    stream::SubcaptureSession::IsShared()};
  const std::optional<LaunchRange> launches = LaunchRangeToSubcapture(settings);
  const std::optional<FrameRange> frames = FrameRangeToSubcapture(settings);
  if (launches || frames) {
    auto pendingCalls = [&blockingCallService] {
      std::vector<std::pair<uint32_t, uint64_t>> calls;
      for (const BlockingCallService::Call& call : blockingCallService.PendingCalls()) {
        calls.emplace_back(call.ThreadId, call.Key);
      }
      return calls;
    };
    auto subcaptureLayer =
        launches
            ? std::make_unique<SubcaptureLayer>(*launches, subcapture.opencl.launches, pendingCalls)
            : std::make_unique<SubcaptureLayer>(*frames, subcapture.frames, pendingCalls);
    m_SubcaptureLayer = subcaptureLayer.get();
    m_PreLayers.push_back(subcaptureLayer.get());
    m_PostLayers.push_back(subcaptureLayer.get());
    m_LayersOwner.push_back(std::move(subcaptureLayer));
  }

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
  PluginDriverFunctions functions = MakePluginDriverFunctions();
  functions.StreamAddresses = &StreamAddresses;
  m_PluginService->LoadPlugins(functions);
  for (const auto& plugin : m_PluginService->GetPlugins()) {
    if (Layer* layer = static_cast<Layer*>(plugin.Impl->getImpl())) {
      m_PreLayers.push_back(layer);
      m_PostLayers.push_back(layer);
    }
  }
}

uint64_t PlayerLayerManager::Shutdown() {
  if (m_SubcaptureLayer != nullptr) {
    m_SubcaptureLayer->Finish();
    m_SubcaptureLayer = nullptr;
  }
  uint64_t failures = 0;
  if (m_LogClErrorLayer != nullptr) {
    m_LogClErrorLayer->LogSummary();
    failures = m_LogClErrorLayer->FailureCount();
    m_LogClErrorLayer = nullptr;
  }
  // The lists point into m_LayersOwner.
  m_PreLayers.clear();
  m_PostLayers.clear();
  m_LayersOwner.clear();
  m_TraceLayerGroup.reset();
  return failures;
}

} // namespace gits::opencl
