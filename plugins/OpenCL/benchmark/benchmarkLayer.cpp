// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "benchmarkLayer.h"

#include "commandsAuto.h"
#include "log.h"

#include <sstream>
#include <string>

namespace gits::opencl {

namespace {

using Clock = std::chrono::steady_clock;

} // namespace

BenchmarkLayer::BenchmarkLayer(const BenchmarkConfig& cfg, gits::MessageBus& msgBus)
    : Layer("BenchmarkPlugin"),
      m_Cfg(cfg),
      m_MsgBus(msgBus),
      m_Writer("OpenCL", BenchmarkWriter::Table::Launches, cfg.Output, msgBus),
      m_LaunchBenchmarkService(cfg.WarmupLaunches) {
  const auto write = [this](Topic, const MessagePtr&) { WriteResults(); };
  if (cfg.IsCapture && !cfg.IsRecording) {
    // No stream is saved, so the results are written when the recorder closes.
    m_SubscriptionIds.push_back(
        m_MsgBus.subscribe({PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER}, write));
    m_SubscriptionIds.push_back(
        m_MsgBus.subscribe({PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT}, write));
  } else if (cfg.IsCapture) {
    // The recorder drops the commands made while it closes, before it saves the stream. It
    // closes when a plugin asks it to and at program exit.
    const auto stop = [this](Topic, const MessagePtr&) {
      m_Stopped.store(true, std::memory_order_relaxed);
    };
    m_SubscriptionIds.push_back(m_MsgBus.subscribe({PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER}, stop));
    m_SubscriptionIds.push_back(m_MsgBus.subscribe({PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT}, stop));
    m_SubscriptionIds.push_back(
        m_MsgBus.subscribe({PUBLISHER_RECORDER, TOPIC_STREAM_SAVED}, write));
  } else {
    m_SubscriptionIds.push_back(m_MsgBus.subscribe({PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT}, write));
  }
}

BenchmarkLayer::~BenchmarkLayer() {
  for (const unsigned id : m_SubscriptionIds) {
    m_MsgBus.unsubscribe(id);
  }
}

bool BenchmarkLayer::Stopped() const {
  return m_Stopped.load(std::memory_order_relaxed);
}

void BenchmarkLayer::Pre(Command&) {
  if (!Stopped() && !m_LaunchBenchmarkService.HasStarted()) {
    m_LaunchBenchmarkService.OnStart(Clock::now());
  }
}

void BenchmarkLayer::Post(Command&) {
  if (!Stopped()) {
    m_LaunchBenchmarkService.OnCommandEnd(Clock::now());
  }
}

void BenchmarkLayer::Post(clEnqueueNDRangeKernelCommand& command) {
  if (Stopped()) {
    return;
  }
  // Every call counts, whatever it returned, so that launch N is the N-th clEnqueueNDRangeKernel
  // of the stream (launchNumbering.h).
  m_LaunchBenchmarkService.OnLaunchEnqueued(command.m_Key, Clock::now());
  Post(static_cast<Command&>(command));
}

void BenchmarkLayer::WriteResults() {
  m_Stopped.store(true, std::memory_order_relaxed);
  if (m_ResultsWritten.exchange(true)) {
    return;
  }

  std::ostringstream stream;
  m_LaunchBenchmarkService.WriteLaunchTimes(stream);
  const LaunchBenchmarkSummary summary = m_LaunchBenchmarkService.GetSummary();
  const std::string file = m_Writer.Write(stream.str(), summary.Launches);
  const std::string written = file.empty() ? "" : ". Launch times written to " + file;
  if (summary.HasWindow) {
    LOG_INFO << "Benchmark: " << summary.MeasuredLaunches << " launches in " << summary.WindowSec
             << " s, " << summary.MeasuredLaunches / summary.WindowSec << " launches/s (excluding "
             << m_Cfg.WarmupLaunches << " warmup launches)" << written;
  } else {
    LOG_INFO << "Benchmark: launches/s: N/A (" << summary.Launches << " launches, warmup "
             << m_Cfg.WarmupLaunches << ")" << written;
  }
  LOG_INFO << "Benchmark: " << summary.Commands << " commands in " << summary.CommandsSec
           << " s, from the start of the first to the end of the last";
}

} // namespace gits::opencl
