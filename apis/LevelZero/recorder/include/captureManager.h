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
#include <mutex>
#include <vector>

namespace gits::levelzero {

class PluginService;
class TraceLayer;
class TraceLayerGroup;

// Whether the configuration asks for a stream (Common.Recorder.Enabled).
bool RecordingEnabled();

// Whether the recorder captures the commands of the application: for a stream, for the
// trace (Common.Shared.Trace) or for plugins (Common.Recorder.Plugins). Otherwise it only
// forwards the calls.
bool CaptureActive();

// The thread of the application that makes a call, as a stream holds it.
uint32_t CurrentThreadId();

// Gives the commands of the application to the layers, the last of which writes them to the
// stream when one is recorded. It is for use only when CaptureActive(); when
// RecordingEnabled(), its construction opens the stream.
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
  // Every key must reach RecordCommand or RecordUnsupportedCommand, or SkipUnrecordedKeys on
  // the thread that reserved it, because the stream is written in the order of the keys.
  // Without a stream the keys only number the commands for the layers, from 1, and are 0 when
  // no layer reads them (see LayerBase::UsesCommandKeys).
  [[nodiscard]] uint64_t CreateCommandKey();

  // Whether the commands the wrappers give the layers have their arguments and the keys of
  // their objects: while a stream is recorded, or when a layer reads them (see
  // LayerBase::UsesCommandArguments). Otherwise they have only their key, thread and result.
  bool BuildsCommandArguments() const {
    return m_BuildsCommandArguments;
  }

  // Held only for explicitly asynchronous submissions (see UsmSubmissionMode), from
  // reserving the key until the driver returned. The order of submission can matter, also for
  // work that waits for an event the host signals later, and the replay submits the work in
  // the order of the keys.
  // A structured exception that leaves the wrapper runs no destructor (see
  // InvokeRecoveringFromException), so the lock is no object of the wrapper: UnlockSubmission
  // is a no-op on a thread that does not hold it, and RecoverFromException calls it.
  void LockSubmission();
  void UnlockSubmission();

  // Skips in the stream the keys the calling thread reserved and did not record, and returns
  // how many there were.
  size_t SkipUnrecordedKeys();

  // The layers a wrapper gives its command to before it calls the driver and after the
  // driver returned. The last one after the driver writes the command to the stream.
  const std::vector<Layer*>& GetPreLayers() const {
    return m_PreLayers;
  }
  const std::vector<Layer*>& GetPostLayers() const {
    return m_PostLayers;
  }

  // Gives `command`, which has no call of the driver, to the layers before and after it.
  template <typename CommandT>
  void GiveToLayers(CommandT& command) {
    for (Layer* layer : m_PreLayers) {
      layer->Pre(command);
    }
    for (Layer* layer : m_PostLayers) {
      layer->Post(command);
    }
  }

  // Writes a command to the stream at the position `command.m_Key`. Takes over
  // `serializer`, which was made from `command`. Only when RecordingEnabled().
  void RecordCommand(const Command& command, stream::CommandSerializer* serializer);

  // Gives the marker of a call of `name`, a command that is not enabled for capture, to
  // the layers, the last of which writes it to the stream at the position `key` when one is
  // recorded.
  void RecordUnsupportedCommand(const char* name, uint64_t key, uint32_t threadId);

  // Gives the layers the marker of where `call`, which returned only when its work on the
  // device ended, returned, at a new key (BlockingCallReturnedCommand).
  void RecordBlockingCallReturned(const Command& call);

  // Whether the recorder still writes the commands to the stream. It does not once it closed,
  // as when a plugin closes it early, and then a command of the application does not need to
  // be recordable.
  [[nodiscard]] bool RecorderAcceptsCommands() const {
    return m_Recorder != nullptr && !m_RecorderClosing;
  }

  // A new key for an object of the application, by which a stream names the object (see
  // handleArgumentUpdaters.h). The numbering is separate from that of the command keys
  // and starts at 1: the key 0 stands for a null handle.
  [[nodiscard]] GITSKey CreateHandleKey() {
    return m_HandleKey.fetch_add(1, std::memory_order_relaxed) + 1;
  }

private:
  CaptureManager();
  ~CaptureManager();

  // Null when no stream is recorded.
  stream::OrderingRecorder* m_Recorder{};
  std::unique_ptr<TraceLayerGroup> m_TraceLayerGroup;
  std::unique_ptr<TraceLayer> m_TraceLayer;
  std::unique_ptr<Layer> m_EncoderLayer;
  std::unique_ptr<PluginService> m_PluginService;
  std::vector<Layer*> m_PreLayers;
  std::vector<Layer*> m_PostLayers;
  bool m_BuildsCommandArguments{};
  bool m_CreatesCommandKeys{};
  std::atomic<uint64_t> m_CommandKey{0};
  std::atomic<GITSKey> m_HandleKey{0};
  std::atomic<bool> m_RecorderClosing{false};
  std::mutex m_SubmissionMutex;
};

} // namespace gits::levelzero
