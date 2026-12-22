// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "playerLayerManager.h"
#include "arguments.h"
#include "configurator.h"
#include "configurationLib.h"
#include "replayCustomizationLayer.h"
#include "gpuPatchLayer.h"
#include "pipelineStateInstrumentationLayer.h"
#include "multithreadedShaderCompilationResolveLayer.h"
#include "multithreadedShaderCompilationScheduleLayer.h"
#include "dstorage/directStorageLayer.h"
#include "dllOverrideUseLayer.h"
#include "debugInfoLayerAuto.h"
#include "debugHelperLayer.h"
#include "logDxErrorLayerAuto.h"
#include "imguiHudLayer.h"
#include "ccodeLayerAuto.h"
#include "messageBus.h"
#include "log.h"

namespace gits {
namespace DirectX {

PlayerLayerManager::PlayerLayerManager() {
  MessageBus::get().subscribe({PUBLISHER_PLUGIN, TOPIC_SKIP_XESS},
                              [this](Topic t, const MessagePtr& m) { m_SkipXess = true; });
}

void PlayerLayerManager::LoadLayers(PlayerManager& playerManager, PluginService& pluginService) {
  auto& cfg = Configurator::Get().directx;

  auto registerResourceCallback = [&playerManager](ObjectKey resourceKey,
                                                   ID3D12Resource* resource) {
    if (!resource) {
      return;
    }
    playerManager.AddObject(resourceKey, resource);
    playerManager.GetGpuAddressService().CreateResource(resourceKey, resource);
  };

  // Load layers from LayerGroups
  m_TraceLayerGroup.LoadLayers();
  m_SubcaptureLayerGroup.LoadLayers();
  m_ExecutionSerializationLayerGroup.LoadLayers();
  m_CommandListSplitLayerGroup.LoadLayers();
  m_ResourceDumpingLayerGroup.LoadLayers();
  m_SkipCallsLayerGroup.LoadLayers();
  m_PortabilityLayerGroup.LoadLayers(registerResourceCallback);
  m_AddressPinningLayerGroup.LoadLayers();
  m_FrameLoopLayerGroup.LoadLayers();

  // Get layers from LayerGroups
  Layer* skipCallsOnConfigLayer = m_SkipCallsLayerGroup.GetLayer("SkipCallsOnConfig");
  Layer* skipCallsOnResultLayer = m_SkipCallsLayerGroup.GetLayer("SkipCallsOnResult");
  Layer* traceLayer = m_TraceLayerGroup.GetLayer("Trace");
  Layer* showExecutionLayer = m_TraceLayerGroup.GetLayer("ShowExecution");
  Layer* portabilityLayer = m_PortabilityLayerGroup.GetLayer("Portability");
  Layer* raytracingAssertionsLayer = m_PortabilityLayerGroup.GetLayer("RaytracingAssertions");
  Layer* stateTrackingLayer = m_SubcaptureLayerGroup.GetLayer("StateTracking");
  Layer* recordingLayer = m_SubcaptureLayerGroup.GetLayer("Recording");
  Layer* commandPreservationLayer = m_SubcaptureLayerGroup.GetLayer("CommandPreservation");
  Layer* analyzerLayer = m_SubcaptureLayerGroup.GetLayer("Analyzer");
  Layer* executionSerializationLayer =
      m_ExecutionSerializationLayerGroup.GetLayer("ExecutionSerialization");
  Layer* commandListSplitLayer = m_CommandListSplitLayerGroup.GetLayer("CommandListSplit");
  Layer* screenshotsLayer = m_ResourceDumpingLayerGroup.GetLayer("Screenshots");
  Layer* resourceDumpLayer = m_ResourceDumpingLayerGroup.GetLayer("ResourceDump");
  Layer* renderTargetsDumpLayer = m_ResourceDumpingLayerGroup.GetLayer("RenderTargetsDump");
  Layer* dispatchOutputsDumpLayer = m_ResourceDumpingLayerGroup.GetLayer("DispatchOutputsDump");
  Layer* pipelineStateDumpLayer = m_ResourceDumpingLayerGroup.GetLayer("PipelineStateDump");
  Layer* pipelineStateInstrumentationLayer =
      m_ResourceDumpingLayerGroup.GetLayer("PipelineStateInstrumentation");
  Layer* accelerationStructuresDumpLayer =
      m_ResourceDumpingLayerGroup.GetLayer("AccelerationStructuresDump");
  Layer* rootSignatureDumpLayer = m_ResourceDumpingLayerGroup.GetLayer("RootSignatureDump");
  Layer* frameLoopLayer = m_FrameLoopLayerGroup.GetLayer("FrameLoop");
  Layer* commandListRecordingLayer = m_FrameLoopLayerGroup.GetLayer("CommandListRecording");
  Layer* objectCreationLayer = m_FrameLoopLayerGroup.GetLayer("ObjectCreation");
  Layer* frameLoopAnalysisLayer = m_FrameLoopLayerGroup.GetLayer("FrameLoopAnalysis");
  Layer* addressPinningLayer = nullptr;
  if (Configurator::Get().common.player.execute) {
    addressPinningLayer = m_AddressPinningLayerGroup.GetLayer("AddressPinningUse");
    if (!addressPinningLayer) {
      addressPinningLayer = m_AddressPinningLayerGroup.GetLayer("AddressPinningStore");
    }
  }

  // Create individual layers
  std::unique_ptr<Layer> replayCustomizationLayer;
  std::unique_ptr<Layer> gpuPatchLayer;
  std::unique_ptr<Layer> multithreadedShaderCompilationResolveLayer;
  std::unique_ptr<Layer> multithreadedShaderCompilationScheduleLayer;
  std::unique_ptr<Layer> directStorageLayer;
  std::unique_ptr<Layer> debugInfoLayer;
  std::unique_ptr<Layer> debugHelperLayer;
  std::unique_ptr<Layer> logDxErrorLayer = std::make_unique<LogDxErrorLayer>();
  std::unique_ptr<Layer> imGuiHUDLayer;
  std::unique_ptr<Layer> dllOverrideUseLayer;
  std::unique_ptr<Layer> ccodeLayer;

  if (Configurator::Get().common.player.execute) {
    replayCustomizationLayer = std::make_unique<ReplayCustomizationLayer>(playerManager);
    if (cfg.player.patchGpuBuffers) {
      auto layer = std::make_unique<GpuPatchLayer>(playerManager);
      if (pipelineStateInstrumentationLayer) {
        // Shader tables of ExecuteIndirect are known only to the layer that patches them. Both
        // layers are released together.
        static_cast<PipelineStateInstrumentationLayer*>(pipelineStateInstrumentationLayer)
            ->SetExecuteIndirectDispatchRaysGetter([gpuPatch = layer.get()](CommandKey callKey) {
              return gpuPatch->GetExecuteIndirectPatchedDispatchRays(callKey);
            });
      }
      gpuPatchLayer = std::move(layer);
    }
    directStorageLayer = std::make_unique<DirectStorageLayer>();
    debugHelperLayer = std::make_unique<DebugHelperLayer>();
    if (Configurator::Get().common.shared.validation.enabled) {
      debugInfoLayer = std::make_unique<DebugInfoLayer>();
    }
    if (Configurator::IsHudEnabledForApi(ApiBool::DX)) {
      if (Configurator::Get().common.player.renderOffscreen) {
        // The HUD is drawn into a window's swapchain, which offscreen replay does not have.
        LOG_WARNING << "HUD is not supported with 'renderOffscreen', disabling it";
      } else {
        imGuiHUDLayer = std::make_unique<ImGuiHUDLayer>();
      }
    }
    dllOverrideUseLayer = std::make_unique<DllOverrideUseLayer>(playerManager, m_SkipXess);
    if (cfg.player.cCode.enabled) {
      // Offscreen replay has no window handles, but the generated code looks up the captured ones.
      GITS_ASSERT(!Configurator::Get().common.player.renderOffscreen,
                  "CCode generation is not supported with 'renderOffscreen'");
      ccodeLayer = std::make_unique<CCodeLayer>();
      const_cast<gits::Configuration&>(Configurator::Get())
          .directx.player.multithreadedShaderCompilation = false;
    }
    if (cfg.player.multithreadedShaderCompilation) {
      multithreadedShaderCompilationResolveLayer =
          std::make_unique<MultithreadedShaderCompilationResolveLayer>(playerManager);
      multithreadedShaderCompilationScheduleLayer =
          std::make_unique<MultithreadedShaderCompilationScheduleLayer>(playerManager);
    }
  }

  // Enable Pre layers
  // Insertion order determines execution order
  auto enablePreLayer = [this](Layer* layer) {
    if (layer) {
      m_PreLayers.push_back(layer);
    }
  };
  // First, so that it keeps the commands as they are in the stream.
  enablePreLayer(commandListRecordingLayer);
  // Before the others, so that the releases it skips are skipped for them.
  enablePreLayer(frameLoopLayer);
  enablePreLayer(skipCallsOnConfigLayer);
  enablePreLayer(skipCallsOnResultLayer);
  enablePreLayer(multithreadedShaderCompilationResolveLayer.get());
  enablePreLayer(debugHelperLayer.get());
  enablePreLayer(traceLayer);
  enablePreLayer(portabilityLayer);
  enablePreLayer(commandPreservationLayer);
  enablePreLayer(dllOverrideUseLayer.get());
  enablePreLayer(stateTrackingLayer);
  enablePreLayer(executionSerializationLayer);
  enablePreLayer(commandListSplitLayer);
  enablePreLayer(analyzerLayer);
  // Before the GPU patch layer, so that it sees the argument buffers of ExecuteIndirect as they
  // are in the stream.
  enablePreLayer(pipelineStateDumpLayer);
  enablePreLayer(gpuPatchLayer.get());
  enablePreLayer(addressPinningLayer);
  enablePreLayer(replayCustomizationLayer.get());
  // After the layers that replace the shader tables of DispatchRays and the argument buffers of
  // ExecuteIndirect by the copies patched for the replay, as it replaces the shader identifiers
  // in the copies and the pipeline these layers set back.
  enablePreLayer(pipelineStateInstrumentationLayer);
  enablePreLayer(raytracingAssertionsLayer);
  enablePreLayer(screenshotsLayer);
  enablePreLayer(debugInfoLayer.get());
  enablePreLayer(recordingLayer);
  enablePreLayer(logDxErrorLayer.get());
  enablePreLayer(multithreadedShaderCompilationScheduleLayer.get());
  enablePreLayer(directStorageLayer.get());
  enablePreLayer(accelerationStructuresDumpLayer);
  enablePreLayer(imGuiHUDLayer.get());
  enablePreLayer(ccodeLayer.get());
  enablePreLayer(frameLoopAnalysisLayer);

  // Enable Post layers
  // Insertion order determines execution order
  auto enablePostLayer = [this](Layer* layer) {
    if (layer) {
      m_PostLayers.push_back(layer);
    }
  };
  enablePostLayer(debugInfoLayer.get());
  enablePostLayer(dllOverrideUseLayer.get());
  enablePostLayer(portabilityLayer);
  enablePostLayer(raytracingAssertionsLayer);
  enablePostLayer(logDxErrorLayer.get());
  enablePostLayer(directStorageLayer.get());
  enablePostLayer(addressPinningLayer);
  enablePostLayer(replayCustomizationLayer.get());
  enablePostLayer(gpuPatchLayer.get());
  enablePostLayer(traceLayer);
  enablePostLayer(showExecutionLayer);
  enablePostLayer(debugHelperLayer.get());
  enablePostLayer(commandPreservationLayer);
  enablePostLayer(stateTrackingLayer);
  enablePostLayer(analyzerLayer);
  enablePostLayer(screenshotsLayer);
  enablePostLayer(resourceDumpLayer);
  enablePostLayer(renderTargetsDumpLayer);
  enablePostLayer(dispatchOutputsDumpLayer);
  enablePostLayer(pipelineStateDumpLayer);
  enablePostLayer(accelerationStructuresDumpLayer);
  enablePostLayer(rootSignatureDumpLayer);
  enablePostLayer(recordingLayer);
  enablePostLayer(executionSerializationLayer);
  enablePostLayer(commandListSplitLayer);
  enablePostLayer(imGuiHUDLayer.get());
  enablePostLayer(ccodeLayer.get());
  enablePostLayer(frameLoopAnalysisLayer);
  enablePostLayer(objectCreationLayer);
  enablePostLayer(frameLoopLayer);

  // Enable plugin layers
  for (const auto& plugin : pluginService.GetPlugins()) {
    Layer* layer = static_cast<Layer*>(plugin.Impl->getImpl());
    enablePreLayer(layer);
    enablePostLayer(layer);
  }

  LOG_INFO << "PlayerManager: Initialized with " << m_PreLayers.size() << " pre-layers and "
           << m_PostLayers.size() << " post-layers";

  // Let layersOwner_ take the ownership of layers
  auto retainLayer = [this](std::unique_ptr<Layer>&& layer) {
    if (layer) {
      m_LayersOwner.push_back(std::move(layer));
    }
  };
  retainLayer(std::move(replayCustomizationLayer));
  retainLayer(std::move(gpuPatchLayer));
  retainLayer(std::move(multithreadedShaderCompilationResolveLayer));
  retainLayer(std::move(multithreadedShaderCompilationScheduleLayer));
  retainLayer(std::move(debugInfoLayer));
  retainLayer(std::move(debugHelperLayer));
  retainLayer(std::move(logDxErrorLayer));
  retainLayer(std::move(directStorageLayer));
  retainLayer(std::move(imGuiHUDLayer));
  retainLayer(std::move(dllOverrideUseLayer));
  retainLayer(std::move(ccodeLayer));
}

void PlayerLayerManager::Reset() {
  m_PreLayers.clear();
  m_PostLayers.clear();

  m_TraceLayerGroup.ResetLayers();
  m_SubcaptureLayerGroup.ResetLayers();
  m_ExecutionSerializationLayerGroup.ResetLayers();
  m_CommandListSplitLayerGroup.ResetLayers();
  m_ResourceDumpingLayerGroup.ResetLayers();
  m_SkipCallsLayerGroup.ResetLayers();
  m_PortabilityLayerGroup.ResetLayers();
  m_AddressPinningLayerGroup.ResetLayers();
  m_FrameLoopLayerGroup.ResetLayers();

  m_LayersOwner.clear();
}

} // namespace DirectX
} // namespace gits
