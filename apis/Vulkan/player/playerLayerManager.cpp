// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "playerLayerManager.h"
#include "playerManager.h"
#include "dispatchTablesHolder.h"
#include "pluginService.h"
#include "replayCustomizationLayer.h"
#include "portabilityLayer.h"
#include "remapSwapchainImagesLayer.h"
#include "remapSwapchainImagesService.h"
#include "log.h"
#include "subcaptureLayer.h"
#include "recordingLayerAuto.h"
#include "analyzerLayerAuto.h"
#include "analyzerResults.h"
#include "configurator.h"
#include "logVkErrorLayerAuto.h"
#include "hudLayer.h"
#include "multithreadedObjectCreationLayer.h"
#include "streamHeader.h"
#include "platform.h"
#include "tools_lite.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#ifdef GITS_PLATFORM_WINDOWS
#include <Windows.h>
#endif

namespace gits {
namespace vulkan {

namespace {

std::string TrimExeExtension(std::string name) {
  constexpr std::string_view ext = ".exe";
  if (name.size() > ext.size() &&
      std::equal(ext.rbegin(), ext.rend(), name.rbegin(), [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) ==
               std::tolower(static_cast<unsigned char>(b));
      })) {
    name.resize(name.size() - ext.size());
  }
  return name;
}

} // namespace

void PlayerLayerManager::LoadLayers(PlayerManager& playerManager, PluginService& pluginService) {

  // Null-driver runs (Common.Player.Execute == false) never dispatch to the
  // driver, so the layers that only adapt commands for real execution
  // (ReplayCustomization, Portability) would operate on results that are never
  // produced.  Skip instantiating them, mirroring the DirectX player.
  const bool execute = Configurator::Get().common.player.execute;

  std::unique_ptr<Layer> replayCustomizationLayer;
  if (execute) {
    replayCustomizationLayer = std::make_unique<ReplayCustomizationLayer>(playerManager);
  }
  std::unique_ptr<Layer> remapSwapchainImagesLayer;
  if (execute && RemapSwapchainImagesService::IsEnabled()) {
    remapSwapchainImagesLayer = std::make_unique<RemapSwapchainImagesLayer>(playerManager);
  }
  std::unique_ptr<Layer> logVkErrorLayer = std::make_unique<LogVkErrorLayer>();

  std::unique_ptr<Layer> portabilityLayer;
  const auto& portabilityCfg = Configurator::Get().vulkan.player.portability;
  if (execute &&
      (portabilityCfg.remapQueueFamilies || portabilityCfg.replaceAccelerationStructureScratch ||
       portabilityCfg.relocateSparseBuffers || portabilityCfg.realignUniformBuffers ||
       portabilityCfg.captureReplayAddressForm != VulkanCaptureReplayAddressForm::KEEP)) {
    portabilityLayer = std::make_unique<PortabilityLayer>(playerManager.GetDispatchTablesHolder());
  }

  const auto& traceCfg = Configurator::Get().common.shared.trace;
  const auto& screenshotsCfg = Configurator::Get().common.shared.screenshots;

  std::unique_ptr<Layer> traceLayer;
  if (traceCfg.enabled) {
    m_TraceLayerGroup = std::make_unique<TraceLayerGroup>();
    traceLayer = m_TraceLayerGroup->GetTraceLayer();
  }

  // The ScreenshotsLayer serves both Common.Shared.Screenshots and the
  // Common.Player.CaptureFrames (--captureFrames) option, which selects frames
  // to dump independently of the screenshots feature; honor either one.
  const bool screenshotsRequested =
      screenshotsCfg.enabled || !Configurator::Get().common.player.captureFrames.empty();
  // Screenshots read the swapchain images back through the driver, so they can
  // only be produced when the API commands are actually executed.  In a
  // null-driver run (Common.Player.Execute == false) there is no live swapchain
  // to dump, so skip the layer and tell the user why.
  // Resources dumps read buffers and images back through the driver as well.
  const bool resourcesDumpRequested = Configurator::Get().vulkan.player.resourcesDump.enabled ||
                                      Configurator::Get().vulkan.player.renderTargetsDump.enabled;
  Layer* screenshotLayer = nullptr;
  Layer* resourcesDumpLayer = nullptr;
  m_ResourceDumpingLayerGroup =
      std::make_unique<ResourceDumpingLayerGroup>(playerManager.GetDispatchTablesHolder());
  if ((screenshotsRequested || resourcesDumpRequested) && execute) {
    m_ResourceDumpingLayerGroup->loadLayers();
    screenshotLayer = m_ResourceDumpingLayerGroup->getScreenshotLayer();
    resourcesDumpLayer = m_ResourceDumpingLayerGroup->getResourcesDumpLayer();
  } else if (screenshotsRequested) {
    LOG_WARNING << "Screenshots/frame capture requested but Common.Player.Execute is false; "
                   "skipping capture (it requires driver execution).";
  }
  if (resourcesDumpRequested && !execute) {
    LOG_WARNING << "Vulkan.Player.ResourcesDump or RenderTargetsDump requested but "
                   "Common.Player.Execute is false; skipping the dump (it requires driver "
                   "execution).";
  }

  // Subcapture-related layers (SubcaptureLayer, RecordingLayer) only make sense
  // when the user has actually requested a subcapture run.  Outside of that
  // mode we must not instantiate them: they install Post overrides for every
  // Vulkan command, which adds per-call overhead, allocates state tracking
  // tables, and (in SubcaptureRecorder's ctor) opens the output stream.
  const auto& cfg = Configurator::Get();
  const std::string frames = stream::SubcaptureSession::Frames();
  const bool subcaptureEnabled = cfg.common.player.subcapture.enabled && !frames.empty();
  // Subcapture reconstructs the live GPU state at the cut point, which requires
  // dispatching the recorded commands to the driver.  A null-driver run cannot
  // do that, so skip the subcapture layers and tell the user why.
  if (subcaptureEnabled && !execute) {
    LOG_WARNING << "Subcapture requested but Common.Player.Execute is false; "
                   "skipping subcapture (recording one requires driver execution).";
  }
  const bool subcaptureActive = subcaptureEnabled && execute;
  // The analysis pass runs whenever no usable analysis file exists yet, as on
  // DirectX. Optimize only decides whether the recording pass restores just the
  // objects the analysis marked as needed or every live object.
  const bool subcaptureAnalysis = subcaptureActive && !AnalyzerResults::IsAnalysis();

  // Same requirement as DirectX subcapture: driver behavior can depend on the
  // process image name, so the player must be renamed to the captured app.
  if (subcaptureActive) {
#ifdef GITS_PLATFORM_WINDOWS
    std::vector<wchar_t> moduleFilename(MAX_PATH + 1, L'\0');
    GetModuleFileNameW(nullptr, moduleFilename.data(), static_cast<DWORD>(moduleFilename.size()));
    const std::string exeName =
        to_string(std::filesystem::path(moduleFilename.data()).filename().u8string());
#else
    const std::string exeName = std::filesystem::read_symlink("/proc/self/exe").filename().string();
#endif
    std::string expectedName = stream::StreamHeader::Get().GetApplicationName();
    // Older Linux streams may lack original_app/app; CustomName is then required.
    if (expectedName.empty()) {
      expectedName = cfg.common.player.executableNameOverride.customName;
    }
    if (expectedName.empty()) {
      LOG_ERROR << "Subcapture - Stream metadata has no application name. Set "
                   "Common.Player.ExecutableNameOverride.Enabled and "
                   "Common.Player.ExecutableNameOverride.CustomName.";
      exit(EXIT_FAILURE);
    }
    if (TrimExeExtension(exeName) != TrimExeExtension(expectedName)) {
      LOG_ERROR << "Subcapture - Executable name \"" << exeName
                << "\" does not match the expected application name \"" << expectedName
                << "\". Set Common.Player.ExecutableNameOverride.Enabled.";
      exit(EXIT_FAILURE);
    }
  }

  std::unique_ptr<Layer> multithreadedObjectCreationLayer;
  if (execute && cfg.vulkan.player.multithreadedShaderCompilation) {
    multithreadedObjectCreationLayer =
        std::make_unique<MultithreadedObjectCreationLayer>(playerManager);
  }

  std::unique_ptr<Layer> subcaptureLayer;
  std::unique_ptr<Layer> analyzerLayer;
  std::unique_ptr<Layer> recordingLayer;
  if (subcaptureAnalysis) {
    // Analysis pass: track state and collect in-range object usage, then dump
    // the analysis file.  No output stream is produced; the user must run again.
    subcaptureLayer =
        std::make_unique<SubcaptureLayer>(playerManager, frames, /*analysisMode=*/true);
    // AnalyzerLayer only collects data that Optimize uses.
    auto* sc = static_cast<SubcaptureLayer*>(subcaptureLayer.get());
    if (sc->GetAnalyzerRaytracingService()) {
      analyzerLayer = std::make_unique<AnalyzerLayer>(*sc->GetAnalyzerService(),
                                                      *sc->GetAnalyzerRaytracingService());
    }
    LOG_INFO << "SUBCAPTURE ANALYSIS. RUN AGAIN FOR SUBCAPTURE RECORDING.";
  } else if (subcaptureActive) {
    subcaptureLayer = std::make_unique<SubcaptureLayer>(playerManager, frames);

    // RecordingLayer shares the recorder and range owned by SubcaptureLayer so
    // it can write every in-range command to the output stream.  It also receives
    // the StateTrackingService pointer so it can store vkCmd* commands into the
    // owning command buffer's recorded-commands log for state restore.
    auto* sc = static_cast<SubcaptureLayer*>(subcaptureLayer.get());
    recordingLayer = std::make_unique<RecordingLayer>(sc->GetRecorder(), sc->GetRange(),
                                                      &sc->GetStateTrackingService());
  }

  auto enablePreLayer = [this](std::unique_ptr<Layer>& layer) {
    if (layer) {
      m_PreLayers.push_back(layer.get());
    }
  };

  // Portability must rewrite queue family indices before any other layer
  enablePreLayer(portabilityLayer);
  enablePreLayer(replayCustomizationLayer);
  enablePreLayer(multithreadedObjectCreationLayer);
  if (traceCfg.enabled && traceCfg.print.preCalls) {
    enablePreLayer(traceLayer);
  }
  // The remap patches the present after trace prints it, before the HUD and screenshots read it.
  enablePreLayer(remapSwapchainImagesLayer);
  if (screenshotLayer) {
    m_PreLayers.push_back(screenshotLayer);
  }
  if (resourcesDumpLayer) {
    m_PreLayers.push_back(resourcesDumpLayer);
  }
  enablePreLayer(subcaptureLayer);
  enablePreLayer(analyzerLayer);
  enablePreLayer(logVkErrorLayer);
  enablePreLayer(recordingLayer);

  std::unique_ptr<Layer> hudLayer;
  if (Configurator::IsHudEnabledForApi(gits::ApiBool::VK)) {
    hudLayer = std::make_unique<HudLayer>(playerManager.GetDispatchTablesHolder());
    enablePreLayer(hudLayer);
  }

  auto enablePostLayer = [this](std::unique_ptr<Layer>& layer) {
    if (layer) {
      m_PostLayers.push_back(layer.get());
    }
  };

  if (Configurator::IsHudEnabledForApi(gits::ApiBool::VK)) {
    enablePostLayer(hudLayer);
  }

  enablePostLayer(portabilityLayer);
  enablePostLayer(logVkErrorLayer);
  // Screenshots and the remap undo their present patches, in reverse Pre order, before later
  // layers read the recorded present.
  if (screenshotLayer) {
    m_PostLayers.push_back(screenshotLayer);
  }
  enablePostLayer(remapSwapchainImagesLayer);
  // The resources dump restores the submission fences and semaphore signals it deferred, which
  // the replay customization tracks.
  if (resourcesDumpLayer) {
    m_PostLayers.push_back(resourcesDumpLayer);
  }
  enablePostLayer(replayCustomizationLayer);
  if (traceCfg.enabled && traceCfg.print.postCalls) {
    enablePostLayer(traceLayer);
  }
  // AnalyzerLayer must run before SubcaptureLayer in the post order: the latter
  // advances the frame counter and dumps the analysis file at range end, so the
  // analyzer needs to observe the final in-range present first.
  enablePostLayer(analyzerLayer);
  enablePostLayer(subcaptureLayer);
  enablePostLayer(recordingLayer);

  auto retainLayer = [this](std::unique_ptr<Layer>&& layer) {
    if (layer) {
      m_LayersOwner.push_back(std::move(layer));
    }
  };

  retainLayer(std::move(portabilityLayer));
  retainLayer(std::move(replayCustomizationLayer));
  retainLayer(std::move(remapSwapchainImagesLayer));
  retainLayer(std::move(multithreadedObjectCreationLayer));
  retainLayer(std::move(logVkErrorLayer));
  retainLayer(std::move(traceLayer));
  // SubcaptureLayer owns the AnalyzerService that AnalyzerLayer references, so it
  // must be retained (and therefore destroyed) after the AnalyzerLayer.
  retainLayer(std::move(subcaptureLayer));
  retainLayer(std::move(analyzerLayer));
  retainLayer(std::move(recordingLayer));
  if (Configurator::IsHudEnabledForApi(gits::ApiBool::VK)) {
    retainLayer(std::move(hudLayer));
  }

  for (const auto& plugin : pluginService.GetPlugins()) {
    Layer* layer = static_cast<Layer*>(plugin.Impl->getImpl());
    if (layer) {
      m_PreLayers.push_back(layer);
      m_PostLayers.push_back(layer);
    }
  }

  PLOGI << "PlayerManager: Initialized with " << m_PreLayers.size() << " pre-layers and "
        << m_PostLayers.size() << " post-layers";
}

void PlayerLayerManager::Shutdown() {
  // Drop the raw Layer* views first so nothing can dereference a layer that is
  // about to be destroyed (plugin layers in these vectors are owned elsewhere).
  m_PreLayers.clear();
  m_PostLayers.clear();
  // Destroy the owned layers and layer groups now, while the caller guarantees
  // the device dispatch tables and driver library are still alive.  Destroying
  // the ResourceDumpingLayerGroup tears down the ScreenshotsLayer, whose
  // SwapchainImagesDumper destructors join their worker threads and so flush the
  // final (and, for a single-frame stream, only) screenshot to disk.
  m_LayersOwner.clear();
  m_ResourceDumpingLayerGroup.reset();
  m_TraceLayerGroup.reset();
}

} // namespace vulkan
} // namespace gits
