// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "captureManager.h"

#include "commandsCustom.h"
#include "configurator.h"
#include "encoderLayerAuto.h"
#include "hostPtrMemoryCapture.h"
#include "log.h"
#include "makePluginDriver.h"
#include "memoryZeroingLayer.h"
#include "messageBus.h"
#include "pluginService.h"
#include "traceLayerAuto.h"
#include "traceLayerGroup.h"
#include "usmMemoryCapture.h"
#include "usmMemoryService.h"

#include <algorithm>

namespace gits::opencl {

bool RecordingEnabled() {
  static const bool enabled = Configurator::Get().common.recorder.enabled;
  return enabled;
}

bool CaptureActive() {
  static const bool active = RecordingEnabled() ||
                             Configurator::Get().common.shared.trace.enabled ||
                             !Configurator::Get().common.recorder.plugins.empty();
  return active;
}

namespace {

// Set by FollowCallbacksForLayers while the capture manager is constructed, before the wrappers
// read it.
bool g_LayerWaits = false;

} // namespace

bool FollowsApplicationCallbacks() {
  return RecordingEnabled() || g_LayerWaits;
}

void FollowCallbacksForLayers(const std::vector<Layer*>& layers) {
  g_LayerWaits = g_LayerWaits || std::ranges::any_of(layers, &Layer::WaitsForCommands);
}

bool ObjectsGetKeys(bool recordingEnabled,
                    const std::vector<Layer*>& preLayers,
                    const std::vector<Layer*>& postLayers) {
  return recordingEnabled || std::ranges::any_of(preLayers, &Layer::UsesHandleKeys) ||
         std::ranges::any_of(postLayers, &Layer::UsesHandleKeys);
}

CaptureManager& CaptureManager::Get() {
  static CaptureManager* instance = new CaptureManager();
  return *instance;
}

PluginDriverFunctions RecorderPluginDriverFunctions() {
  PluginDriverFunctions functions = MakePluginDriverFunctions();
  // The plugins wait only for commands that completed.
  functions.clWaitForEvents = &WaitForCompletedCommands;
  functions.InApplicationCallback = &UsmMemoryService::CallbackScope::Active;
  return functions;
}

CaptureManager::CaptureManager() {
  m_TraceLayerGroup = std::make_unique<TraceLayerGroup>();
  const bool tracesPreCalls = m_TraceLayerGroup->TracesPreCalls();
  const bool tracesPostCalls = m_TraceLayerGroup->TracesPostCalls();
  if (tracesPreCalls || tracesPostCalls) {
    m_TraceLayer = m_TraceLayerGroup->CreateLayer();
  }
  if (tracesPreCalls) {
    m_PreLayers.push_back(m_TraceLayer.get());
  }
  if (tracesPostCalls) {
    m_PostLayers.push_back(m_TraceLayer.get());
  }
  // The layer that writes the stream is there only when a stream is recorded, and so is the
  // ones that follow host and shared memory of unified shared memory and the memory objects
  // created with CL_MEM_USE_HOST_PTR for it.
  if (RecordingEnabled()) {
    m_Recorder = &stream::RecordingSession::Get().GetOrderingRecorder();
    m_UsmMemoryLayer = CreateUsmMemoryLayer();
    m_HostPtrMemoryLayer = CreateHostPtrMemoryLayer();
    m_EncoderLayer = std::make_unique<EncoderLayer>(*this);
  }
  // Before the other layers, which thus see the memory zeroed.
  if (Configurator::Get().opencl.recorder.zeroMemoryAfterCreation) {
    m_MemoryZeroingLayer = std::make_unique<MemoryZeroingLayer>(
        "OpenCL.Recorder.ZeroMemoryAfterCreation",
        [](uint64_t address) { return reinterpret_cast<void*>(static_cast<uintptr_t>(address)); });
    m_PostLayers.push_back(m_MemoryZeroingLayer.get());
  }
  if (m_UsmMemoryLayer) {
    m_PostLayers.push_back(m_UsmMemoryLayer.get());
  }
  if (m_HostPtrMemoryLayer) {
    m_PostLayers.push_back(m_HostPtrMemoryLayer.get());
  }
  if (m_EncoderLayer) {
    m_PostLayers.push_back(m_EncoderLayer.get());
  }
  // The plugin layers follow the encoder, as in the other backends.
  m_PluginService = std::make_unique<PluginService>();
  m_PluginService->LoadPlugins(RecorderPluginDriverFunctions());
  for (const auto& plugin : m_PluginService->GetPlugins()) {
    if (Layer* layer = static_cast<Layer*>(plugin.Impl->getImpl())) {
      m_PreLayers.push_back(layer);
      m_PostLayers.push_back(layer);
    }
  }
  FollowCallbacksForLayers(m_PreLayers);
  m_MapsHandles = ObjectsGetKeys(RecordingEnabled(), m_PreLayers, m_PostLayers);
  if (!m_MapsHandles) {
    LOG_INFO << "The enabled layers read no keys of OpenCL objects, so the recorder gives keys "
                "only to contexts and semaphores.";
  }
  // The manager is never destroyed, so the trace files are flushed when the process exits.
  // Subscribed last, as a constructor that throws leaves the handler on destroyed members.
  MessageBus::get().subscribe({PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT},
                              [this](Topic, const MessagePtr&) { m_TraceLayerGroup->Flush(); });
}

CaptureManager::~CaptureManager() = default;

void CaptureManager::RecordCommand(const Command& command, stream::CommandSerializer* serializer) {
  m_Recorder->Record(command.m_Key, serializer);
}

void CaptureManager::RecordUnsupportedCommand(const char* name, uint64_t key, uint32_t threadId) {
  UnsupportedCommand command(threadId, name);
  command.m_Key = key;
  for (Layer* layer : m_PreLayers) {
    layer->Pre(command);
  }
  for (Layer* layer : m_PostLayers) {
    layer->Post(command);
  }
}

void CaptureManager::RecordBlockingCallReturned(const Command& call) {
  RecordBlockingCallReturned(call, CreateCommandKey());
}

void CaptureManager::RecordBlockingCallReturned(const Command& call, uint64_t key) {
  BlockingCallReturnedCommand command(call.m_ThreadId, call.m_Key);
  command.m_Key = key;
  for (Layer* layer : m_PreLayers) {
    layer->Pre(command);
  }
  for (Layer* layer : m_PostLayers) {
    layer->Post(command);
  }
}

} // namespace gits::opencl
