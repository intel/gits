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
#include "pluginDriver.h"
#include "recordingSession.h"

#include <atomic>
#include <cstdint>
#include <memory>
#include <vector>

namespace gits::opencl {

class PluginService;
class TraceLayerGroup;

// Whether the configuration asks for a stream (Common.Recorder.Enabled). Without one the
// recorder forwards the calls of the application and records nothing.
bool RecordingEnabled();

// Whether the wrappers give the commands of the application to the layers of the capture
// manager: when a stream is recorded, and when a layer that needs none is enabled: the trace
// (Common.Shared.Trace) or a plugin (Common.Recorder.Plugins). Otherwise a wrapper only
// forwards the call. Without a stream the encoder, the layer that writes one, is not there.
bool CaptureActive();

// Whether the driver gets callbacks of the recorder in place of the application's (see
// applicationCallback.h): when a stream is recorded, and when a layer waits for commands
// (FollowCallbacksForLayers), which it must not in a callback. Otherwise the driver gets the
// application's.
bool FollowsApplicationCallbacks();

// Makes FollowsApplicationCallbacks true if a layer of `layers` waits for commands
// (Layer::WaitsForCommands). The capture manager calls it with its layers before a command gives
// the driver a callback.
void FollowCallbacksForLayers(const std::vector<Layer*>& layers);

// The functions of the driver that the recorder gives its plugins (see PluginDriverFunctions).
PluginDriverFunctions RecorderPluginDriverFunctions();

// Whether the objects of the application get keys with the layers `preLayers` and `postLayers`
// (CaptureManager::MapsHandles): when a stream is recorded, or a layer reads them
// (Layer::UsesHandleKeys).
bool ObjectsGetKeys(bool recordingEnabled,
                    const std::vector<Layer*>& preLayers,
                    const std::vector<Layer*>& postLayers);

// Gives the commands of the application to the layers, the last of which writes them to the
// stream when one is recorded. Its construction opens the stream then, so it is for use only
// when CaptureActive().
class CaptureManager {
public:
  // Constructed by the first call that asks for it and never destroyed: the stream is
  // closed when the process exits, and other threads may still be in a wrapper then.
  static CaptureManager& Get();
  CaptureManager(const CaptureManager&) = delete;
  CaptureManager& operator=(const CaptureManager&) = delete;

  // The position of a command in the stream. A wrapper reserves it before it calls the
  // driver, so that the commands of different threads are in the stream in the order in
  // which the application made them. A command that waits for other commands reserves it
  // when the driver returned, after the commands other threads made while it waited (see
  // WAITING_COMMANDS in codegen/generator_recorder.py); a blocking call of an enqueue, or
  // clFinish, keeps its key and is followed by a BlockingCallReturnedCommand
  // (RecordBlockingCallReturned).
  // Every key must reach RecordCommand or RecordUnsupportedCommand, because the stream is
  // written in the order of the keys.
  [[nodiscard]] uint64_t CreateCommandKey() {
    return CreateCommandKeys(1);
  }
  // The first of `count` keys in a row, which no other thread takes keys between.
  [[nodiscard]] uint64_t CreateCommandKeys(uint64_t count) {
    return m_Recorder ? stream::RecordingSession::Get().CreateCommandKeyRange(count)
                      : m_CommandKey.fetch_add(count, std::memory_order_relaxed) + 1;
  }

  // The layers a wrapper gives its command to before it calls the driver and after the
  // driver returned. The last one after the driver writes the command to the stream;
  // before it come the layer that traces the command, if the configuration asks for a
  // trace (Common.Shared.Trace), and the one that follows host and shared memory of unified
  // shared memory (see usmMemoryCapture.h). Without a stream, neither the last layer nor the
  // one that follows the memory is there.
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

  // Gives the marker of where the blocking call `call` of an enqueue, or of clFinish, returned
  // to the layers, which write it to the stream at a new key (see BlockingCallReturnedCommand).
  // A wrapper calls it after it gave the call to the layers, whether or not the call succeeded.
  // The recorder may give the key it reserved for the marker.
  void RecordBlockingCallReturned(const Command& call);
  void RecordBlockingCallReturned(const Command& call, uint64_t key);

  // A new key for an object of the application, by which a stream names the object (see
  // handleArgumentUpdaters.h). The numbering is separate from that of the command keys
  // and starts at 1: the key 0 stands for a null handle.
  [[nodiscard]] GITSKey CreateHandleKey() {
    return m_HandleUniqueKey.fetch_add(1, std::memory_order_relaxed) + 1;
  }

  // Whether the objects of the application get keys (ObjectsGetKeys). Decided once, as whether a
  // stream is recorded does not change while the process runs. Otherwise the keys of the objects in the commands are 0,
  // except those of contexts and semaphores (see HasKeys in handleArgumentUpdaters.h).
  bool MapsHandles() const {
    return m_MapsHandles;
  }

private:
  CaptureManager();
  ~CaptureManager();

  // Null when no stream is recorded.
  stream::OrderingRecorder* m_Recorder{};
  std::unique_ptr<TraceLayerGroup> m_TraceLayerGroup;
  std::unique_ptr<Layer> m_TraceLayer;
  std::unique_ptr<Layer> m_MemoryZeroingLayer;
  std::unique_ptr<Layer> m_UsmMemoryLayer;
  std::unique_ptr<Layer> m_HostPtrMemoryLayer;
  std::unique_ptr<Layer> m_EncoderLayer;
  std::unique_ptr<PluginService> m_PluginService;
  std::vector<Layer*> m_PreLayers;
  std::vector<Layer*> m_PostLayers;
  bool m_MapsHandles{};
  std::atomic<uint64_t> m_CommandKey{0};
  std::atomic<GITSKey> m_HandleUniqueKey{0};
};

} // namespace gits::opencl
