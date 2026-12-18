// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandIndexAuto.h"
#include "layerAuto.h"
#include "messageBus.h"
#include "statisticsWriter.h"

#include <array>
#include <atomic>
#include <cstdint>
#include <map>
#include <mutex>
#include <string>
#include <vector>

namespace gits::opencl {

struct StatisticsConfig {
  std::string Output;
  bool IsCapture{};
  // Whether the recorder writes a stream (Common.Recorder.Enabled).
  bool IsRecording{};
};

// Counts the commands by name, those that are not enabled for capture included, and writes the
// counts when the player exits, when the recorder saved the stream, or, when it writes none,
// when it closes. In the recorder it counts the commands up to the close of the recorder, which
// a plugin may ask for before the application exits. Needs no stream to count: the commands it
// sees are the commands the layers are given, from any thread of the application.
// The marker of where a blocking call returned, what the host wrote to unified shared memory and
// the events GITS holds of the commands that may write it are not calls of the application and
// are not counted.
// A command enabled for capture has a counter of its own (commandIndexAuto.h), which the threads
// of the application increment without a lock; a command that is not enabled is counted by its
// name under the lock. When the counting stops, the counts are taken from the counters together
// with a mark that tells each later increment that it is not counted.
class StatisticsLayer : public Layer {
public:
  StatisticsLayer(const StatisticsConfig& cfg, gits::MessageBus& msgBus);
  ~StatisticsLayer() override;
  StatisticsLayer(const StatisticsLayer&) = delete;
  StatisticsLayer& operator=(const StatisticsLayer&) = delete;

  void Post(Command& command) override;
  void Post(BlockingCallReturnedCommand&) override {}
  void Post(UsmMemoryUpdateCommand&) override {}
  void Post(UsmWriterEventCommand&) override {}
  void Post(BufferContentsCommand&) override {}

  // Reads only the identifier and the name of a command.
  bool UsesHandleKeys() const override {
    return false;
  }

private:
  friend class StatisticsLayerTest;

  // Set in each counter when the counts are taken from it.
  static constexpr uint64_t STOPPED = uint64_t{1} << 63;

  // Counts a call of `command`. Returns whether the call is in the counts written, that is,
  // whether it came before the counting stopped.
  bool Count(const Command& command);
  void Stop();
  void WriteResults();

  const StatisticsConfig m_Cfg;
  gits::MessageBus& m_MsgBus;
  gits::StatisticsWriter m_Writer;
  std::vector<unsigned> m_SubscriptionIds;
  // The calls of each command enabled for capture, by its index, and STOPPED.
  std::array<std::atomic<uint64_t>, COMMAND_INDEX_COUNT> m_Calls{};
  // Guards what follows it.
  std::mutex m_Mutex;
  // Whether the commands are no longer counted.
  bool m_Stopped{};
  // The calls of each command enabled for capture, by its index, when the counting stopped.
  std::array<uint64_t, COMMAND_INDEX_COUNT> m_CallsAtStop{};
  bool m_ResultsWritten{};
  // The calls of the commands without an index, by name.
  std::map<std::string, unsigned> m_CallsByName;
};

} // namespace gits::opencl
