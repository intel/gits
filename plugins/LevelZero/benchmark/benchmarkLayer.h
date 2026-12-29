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
#include "pluginUtils.h"

#include <atomic>

namespace gits::levelzero {

// Measures the CPU time between kernel launches and of all Level Zero commands. A launch is a
// call of zeCommandListAppendLaunchKernel, zeCommandListAppendLaunchKernelWithParameters,
// zeCommandListAppendLaunchCooperativeKernel, zeCommandListAppendLaunchKernelIndirect or
// zeCommandListAppendLaunchMultipleKernelsIndirect, or, while no stream is recorded, of
// zeCommandListAppendLaunchKernelWithArguments, to an immediate command list or not, and launch N
// is the N-th of them in the stream, whatever it returned. A command list executed more
// than once has its launches counted once. Writes the time of each launch to Output when the
// player exits, when the recorder saved the stream, or, when it writes none, when it closes; or
// next to Output when the benchmark plugin of another API writes Output (BenchmarkWriter). In
// the recorder it measures the commands up to the close of the recorder, which a plugin may ask
// for before the application exits. It changes no command, and needs no stream.
class BenchmarkLayer : public Layer {
public:
  BenchmarkLayer(const BenchmarkConfig& cfg, gits::MessageBus& msgBus);
  BenchmarkLayer(const BenchmarkLayer&) = delete;
  BenchmarkLayer& operator=(const BenchmarkLayer&) = delete;

  void Pre(Command& command) override;
  void Post(Command& command) override;
  void Post(zeCommandListAppendLaunchKernelCommand& command) override;
  void Post(zeCommandListAppendLaunchKernelWithParametersCommand& command) override;
  void Post(zeCommandListAppendLaunchCooperativeKernelCommand& command) override;
  void Post(zeCommandListAppendLaunchKernelIndirectCommand& command) override;
  void Post(zeCommandListAppendLaunchMultipleKernelsIndirectCommand& command) override;
  // A launch of a kernel by zeCommandListAppendLaunchKernelWithArguments, which GITS cannot record
  // yet, reaches the layers by name only, as does any other command it cannot record.
  void Post(UnsupportedCommand& command) override;
  // Commands of GITS, which the application did not call, count and time nothing.
  void Pre(MemoryUpdateCommand&) override {}
  void Post(MemoryUpdateCommand&) override {}
  void Pre(BlockingCallReturnedCommand&) override {}
  void Post(BlockingCallReturnedCommand&) override {}

  // Reads only the key of a launch, which orders the launches.
  bool UsesCommandArguments() const override {
    return false;
  }

private:
  bool Stopped() const;
  void OnLaunch(Command& command);
  void WriteResults();

  const BenchmarkConfig m_Cfg;
  BenchmarkWriter m_Writer;
  CpuLaunchBenchmarkService m_LaunchBenchmarkService;
  std::atomic<bool> m_ResultsWritten{false};
  // Last, so that it unsubscribes before the members its callbacks use are destroyed.
  gits::ResultSubscriptions m_Subscriptions;
};

} // namespace gits::levelzero
