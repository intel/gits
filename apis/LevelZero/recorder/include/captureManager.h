// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "command.h"
#include "commandSerializer.h"
#include "layerAuto.h"
#include "recordingSession.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace gits::levelzero {

class TraceLayer;
class TraceLayerGroup;

// Whether the configuration asks for a stream (Common.Recorder.Enabled). Without one the
// recorder forwards the calls of the application and records nothing.
bool RecordingEnabled();

// The thread of the application that makes a call, as a stream holds it.
uint32_t CurrentThreadId();

// Gives the commands of the application to the layers, the last of which writes them to the
// stream. Its construction opens the stream, so it is for use only when RecordingEnabled().
class CaptureManager {
public:
  // Constructed by the first call that asks for it and never destroyed: the stream is
  // closed when the process exits, and other threads may still be in a wrapper then.
  static CaptureManager& Get();
  CaptureManager(const CaptureManager&) = delete;
  CaptureManager& operator=(const CaptureManager&) = delete;

  // The position of a command in the stream, shared with the recorders of the other APIs.
  // A wrapper reserves it before it calls the driver, so that the commands of different
  // threads are in the stream in the order in which the application made them. A command
  // that waits for other commands reserves it when the driver returned, after the commands
  // other threads made while it waited (see WAITING_COMMANDS in
  // codegen/generator_recorder.py).
  // Every key must reach RecordCommand or RecordUnsupportedCommand, because the stream is
  // written in the order of the keys.
  [[nodiscard]] uint64_t CreateCommandKey() {
    return stream::RecordingSession::Get().CreateCommandKey();
  }

  // The layers a wrapper gives its command to before it calls the driver and after the
  // driver returned. The last one after the driver writes the command to the stream.
  const std::vector<Layer*>& GetPreLayers() const {
    return m_PreLayers;
  }
  const std::vector<Layer*>& GetPostLayers() const {
    return m_PostLayers;
  }

  // Writes a command to the stream at the position `command.m_Key`. Takes over
  // `serializer`, which was made from `command`.
  void RecordCommand(const Command& command, stream::CommandSerializer* serializer);

  // Gives the marker of a call of `name`, a command that is not enabled for capture, to
  // the layers, which write it to the stream at the position `key`.
  void RecordUnsupportedCommand(const char* name, uint64_t key, uint32_t threadId);

  // A new key for an object of the application, by which a stream names the object (see
  // handleArgumentUpdaters.h). The numbering is separate from that of the command keys
  // and starts at 1: the key 0 stands for a null handle.
  [[nodiscard]] GITSKey CreateHandleKey() {
    return m_HandleKey.fetch_add(1, std::memory_order_relaxed) + 1;
  }

private:
  CaptureManager();
  ~CaptureManager();

  stream::OrderingRecorder& m_Recorder;
  std::unique_ptr<TraceLayerGroup> m_TraceLayerGroup;
  std::unique_ptr<TraceLayer> m_TraceLayer;
  std::unique_ptr<Layer> m_EncoderLayer;
  std::vector<Layer*> m_PreLayers;
  std::vector<Layer*> m_PostLayers;
  std::atomic<GITSKey> m_HandleKey{0};
};

} // namespace gits::levelzero
