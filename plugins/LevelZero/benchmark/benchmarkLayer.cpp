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
#include <string_view>

namespace gits::levelzero {

namespace {

using Clock = CpuLaunchBenchmarkService::Clock;

} // namespace

BenchmarkLayer::BenchmarkLayer(const BenchmarkConfig& cfg, gits::MessageBus& msgBus)
    : Layer("BenchmarkPlugin"),
      m_Cfg(cfg),
      m_Writer("LevelZero", BenchmarkWriter::Table::Launches, cfg.Output, msgBus),
      m_LaunchBenchmarkService(cfg.WarmupLaunches),
      m_Subscriptions(
          msgBus,
          cfg.IsCapture,
          cfg.IsRecording,
          [this] { WriteResults(); },
          [this] { m_LaunchBenchmarkService.Stop(); }) {}

bool BenchmarkLayer::Stopped() const {
  return m_LaunchBenchmarkService.Stopped();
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

void BenchmarkLayer::Post(zeCommandListAppendLaunchKernelCommand& command) {
  OnLaunch(command);
}

void BenchmarkLayer::Post(zeCommandListAppendLaunchKernelWithParametersCommand& command) {
  OnLaunch(command);
}

void BenchmarkLayer::Post(zeCommandListAppendLaunchCooperativeKernelCommand& command) {
  OnLaunch(command);
}

void BenchmarkLayer::Post(zeCommandListAppendLaunchKernelIndirectCommand& command) {
  OnLaunch(command);
}

void BenchmarkLayer::Post(zeCommandListAppendLaunchMultipleKernelsIndirectCommand& command) {
  OnLaunch(command);
}

void BenchmarkLayer::Post(UnsupportedCommand& command) {
  if (std::string_view(command.GetName()) == "zeCommandListAppendLaunchKernelWithArguments") {
    // Recording the launch also records the end of the command.
    OnLaunch(command);
    return;
  }
  Post(static_cast<Command&>(command));
}

void BenchmarkLayer::OnLaunch(Command& command) {
  if (Stopped()) {
    return;
  }
  // Every call counts, whatever it returned, so that a recording and its replay number the
  // launches alike when one fails in only one of them.
  m_LaunchBenchmarkService.OnLaunchAppended(command.m_Key, Clock::now());
}

void BenchmarkLayer::WriteResults() {
  m_LaunchBenchmarkService.Stop();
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

} // namespace gits::levelzero
