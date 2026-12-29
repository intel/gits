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

#include <windows.h>

namespace gits::levelzero {

bool RecordingEnabled() {
  static const bool enabled = Configurator::Get().common.recorder.enabled;
  return enabled;
}

uint32_t CurrentThreadId() {
  return GetCurrentThreadId();
}

CaptureManager& CaptureManager::Get() {
  static CaptureManager* instance = new CaptureManager();
  return *instance;
}

CaptureManager::CaptureManager()
    : m_Recorder(stream::RecordingSession::Get().GetOrderingRecorder()),
      m_EncoderLayer(std::make_unique<EncoderLayer>(*this)) {
  m_PostLayers.push_back(m_EncoderLayer.get());
}

CaptureManager::~CaptureManager() = default;

void CaptureManager::RecordCommand(const Command& command, stream::CommandSerializer* serializer) {
  m_Recorder.Record(command.m_Key, serializer);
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

} // namespace gits::levelzero
