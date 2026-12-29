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
#include "log.h"
#include "makePluginDriver.h"
#include "messageBus.h"
#include "pluginService.h"
#include "traceLayerAuto.h"
#include "traceLayerGroup.h"

#include <windows.h>

#include <algorithm>
#include <iterator>

namespace gits::levelzero {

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

uint32_t CurrentThreadId() {
  return GetCurrentThreadId();
}

CaptureManager& CaptureManager::Get() {
  static CaptureManager* instance = new CaptureManager();
  return *instance;
}

CaptureManager::CaptureManager() {
  // The stream is opened first, so that the trace files are named after the application
  // the stream names.
  if (RecordingEnabled()) {
    m_Recorder = &stream::RecordingSession::Get().GetOrderingRecorder();
    m_EncoderLayer = std::make_unique<EncoderLayer>(*this);
  }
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
  if (m_EncoderLayer) {
    m_PostLayers.push_back(m_EncoderLayer.get());
  }
  m_PluginService = std::make_unique<PluginService>();
  // Never destroyed, as the plugins keep it.
  static const PluginDriverFunctions pluginDriver = MakePluginDriverFunctions();
  m_PluginService->LoadPlugins(&pluginDriver);
  for (const auto& plugin : m_PluginService->GetPlugins()) {
    if (Layer* layer = static_cast<Layer*>(plugin.Impl->getImpl())) {
      m_PreLayers.push_back(layer);
      m_PostLayers.push_back(layer);
    }
  }
  const auto anyLayer = [this](bool (LayerBase::*uses)() const) {
    const auto usedBy = [uses](const Layer* layer) { return (layer->*uses)(); };
    return std::ranges::any_of(m_PreLayers, usedBy) || std::ranges::any_of(m_PostLayers, usedBy);
  };
  m_BuildsCommandArguments = m_Recorder != nullptr || anyLayer(&LayerBase::UsesCommandArguments);
  m_CreatesCommandKeys = m_Recorder != nullptr || anyLayer(&LayerBase::UsesCommandKeys);
  if (!m_BuildsCommandArguments || !m_CreatesCommandKeys) {
    const char* unread = "keys";
    if (!m_BuildsCommandArguments) {
      unread = m_CreatesCommandKeys ? "arguments" : "arguments and keys";
    }
    LOG_INFO << "No enabled layer reads the " << unread
             << " of Level Zero commands, so the commands are given to the layers without them.";
  }
  // The manager is never destroyed, so the handlers stay valid and the trace files are flushed
  // when the process exits. Subscribed last, as a constructor that throws leaves the handlers on
  // destroyed members.
  MessageBus::get().subscribe({PUBLISHER_RECORDER, TOPIC_RECORDER_CLOSING},
                              [this](Topic, const MessagePtr&) { m_RecorderClosing = true; });
  MessageBus::get().subscribe({PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT},
                              [this](Topic, const MessagePtr&) { m_TraceLayerGroup->Flush(); });
}

CaptureManager::~CaptureManager() = default;

namespace {
// The keys the thread reserved in the stream and did not record yet.
thread_local std::vector<uint64_t> t_UnrecordedKeys;
// Whether the thread holds the submission lock.
thread_local bool t_HoldsSubmission{};
} // namespace

void CaptureManager::LockSubmission() {
  m_SubmissionMutex.lock();
  t_HoldsSubmission = true;
}

void CaptureManager::UnlockSubmission() {
  if (t_HoldsSubmission) {
    t_HoldsSubmission = false;
    m_SubmissionMutex.unlock();
  }
}

uint64_t CaptureManager::CreateCommandKey() {
  if (m_Recorder == nullptr) {
    return m_CreatesCommandKeys ? m_CommandKey.fetch_add(1, std::memory_order_relaxed) + 1 : 0;
  }
  const uint64_t key = stream::RecordingSession::Get().CreateCommandKey();
  t_UnrecordedKeys.push_back(key);
  return key;
}

size_t CaptureManager::SkipUnrecordedKeys() {
  const size_t count = t_UnrecordedKeys.size();
  for (const uint64_t key : t_UnrecordedKeys) {
    m_Recorder->Skip(key);
  }
  t_UnrecordedKeys.clear();
  return count;
}

void CaptureManager::RecordCommand(const Command& command, stream::CommandSerializer* serializer) {
  const auto unrecorded =
      std::find(t_UnrecordedKeys.rbegin(), t_UnrecordedKeys.rend(), command.m_Key);
  if (unrecorded != t_UnrecordedKeys.rend()) {
    t_UnrecordedKeys.erase(std::next(unrecorded).base());
  }
  m_Recorder->Record(command.m_Key, serializer);
}

void CaptureManager::RecordUnsupportedCommand(const char* name, uint64_t key, uint32_t threadId) {
  UnsupportedCommand command(threadId, name);
  command.m_Key = key;
  GiveToLayers(command);
}

void CaptureManager::RecordBlockingCallReturned(const Command& call) {
  BlockingCallReturnedCommand command(call.m_ThreadId, call.m_Key);
  command.m_Key = CreateCommandKey();
  GiveToLayers(command);
}

} // namespace gits::levelzero
