// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "benchmarkWriter.h"
#include "config.h"
#include "cpuLaunchBenchmarkService.h"
#include "layerAuto.h"
#include "messageBus.h"

#include <atomic>
#include <vector>

namespace gits::opencl {

// Measures the CPU time between kernel launches (clEnqueueNDRangeKernel) and of all OpenCL
// commands. Writes the time of each launch to Output when the player exits, when the recorder
// saved the stream, or, when it writes none, when it closes; or next to Output when the
// benchmark plugin of an API with frames writes Output (BenchmarkWriter). In the recorder it
// measures the commands up to the close of the recorder, which a plugin may ask for before the
// application exits. It changes no command, and needs no stream.
class BenchmarkLayer : public Layer {
public:
  BenchmarkLayer(const BenchmarkConfig& cfg, gits::MessageBus& msgBus);
  ~BenchmarkLayer() override;
  BenchmarkLayer(const BenchmarkLayer&) = delete;
  BenchmarkLayer& operator=(const BenchmarkLayer&) = delete;

  void Pre(Command& command) override;
  void Post(Command& command) override;
  void Post(clEnqueueNDRangeKernelCommand& command) override;

  // Reads only the key of a command, its position in the stream.
  bool UsesHandleKeys() const override {
    return false;
  }

private:
  bool Stopped() const;
  void WriteResults();

  const BenchmarkConfig m_Cfg;
  gits::MessageBus& m_MsgBus;
  BenchmarkWriter m_Writer;
  CpuLaunchBenchmarkService m_LaunchBenchmarkService;
  std::vector<unsigned> m_SubscriptionIds;
  // Whether the commands are no longer measured.
  std::atomic<bool> m_Stopped{false};
  std::atomic<bool> m_ResultsWritten{false};
};

} // namespace gits::opencl
