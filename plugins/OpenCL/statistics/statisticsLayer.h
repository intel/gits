// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "messageBus.h"
#include "statisticsWriter.h"

#include <map>
#include <mutex>
#include <string>

namespace gits::opencl {

struct StatisticsConfig {
  std::string Output;
  bool IsCapture{};
};

// Counts the commands by name, those that are not enabled for capture included, and writes the
// counts when the player or the recorded application exits. Needs no stream to count: the
// commands it sees are the commands the layers are given, from any thread of the application.
// The marker of where a blocking call returned, what the host wrote to unified shared memory and
// the events GITS holds of the commands that may write it are not calls of the application and
// are not counted.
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

private:
  void WriteResults();

  const StatisticsConfig m_Cfg;
  gits::MessageBus& m_MsgBus;
  gits::StatisticsWriter m_Writer;
  unsigned m_SubscriptionId{};
  // Guards what follows it.
  std::mutex m_Mutex;
  unsigned m_CallsNum{};
  std::map<std::string, unsigned> m_Calls;
};

} // namespace gits::opencl
