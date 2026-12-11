// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "cpuLaunchBenchmarkService.h"

#include <algorithm>

namespace gits::opencl {

namespace {

double ToSeconds(CpuLaunchBenchmarkService::Clock::duration duration) {
  return std::chrono::duration_cast<std::chrono::nanoseconds>(duration).count() * 0.000'000'001;
}

} // namespace

void CpuLaunchBenchmarkService::OnStart(Clock::time_point time) {
  const std::lock_guard<std::mutex> lock(m_Mutex);
  if (m_Started.load(std::memory_order_relaxed)) {
    return;
  }
  m_StartTime = time;
  m_Started.store(true, std::memory_order_release);
}

void CpuLaunchBenchmarkService::OnCommandEnd(Clock::time_point time) {
  m_Commands.fetch_add(1, std::memory_order_relaxed);
  // Commands of several threads end in any order; the latest end is kept.
  const Clock::rep end = time.time_since_epoch().count();
  Clock::rep last = m_LastCommandEnd.load(std::memory_order_relaxed);
  while (last < end &&
         !m_LastCommandEnd.compare_exchange_weak(last, end, std::memory_order_relaxed)) {
  }
}

void CpuLaunchBenchmarkService::OnLaunchEnqueued(uint64_t key, Clock::time_point time) {
  const std::lock_guard<std::mutex> lock(m_Mutex);
  // Launches of several threads return in any order.
  const auto position = std::upper_bound(
      m_Launches.begin(), m_Launches.end(), key,
      [](uint64_t value, const LaunchEnqueued& launch) { return value < launch.Key; });
  m_Launches.insert(position, LaunchEnqueued{key, time});
}

void CpuLaunchBenchmarkService::WriteLaunchTimes(std::ostream& stream) {
  const std::lock_guard<std::mutex> lock(m_Mutex);
  stream << "Launch#,Time[sec]\n";
  for (size_t i = 0; i < m_Launches.size(); ++i) {
    const Clock::time_point begin = i == 0 ? m_StartTime : m_Launches[i - 1].Time;
    const Clock::time_point end = m_Launches[i].Time;
    stream << (i + 1) << "," << (end > begin ? ToSeconds(end - begin) : 0.0) << "\n";
  }
}

LaunchBenchmarkSummary CpuLaunchBenchmarkService::GetSummary() {
  const std::lock_guard<std::mutex> lock(m_Mutex);
  LaunchBenchmarkSummary summary;
  summary.Launches = m_Launches.size();
  // Anchor at the enqueue of the WarmupLaunches-th launch, so that the window spans exactly the
  // launches after it. With no warm-up, anchor at the enqueue of the first launch, which leaves
  // the first launch out of the window, as its time starts with the first command.
  const size_t warmup = m_WarmupLaunches;
  if (summary.Launches > warmup) {
    const size_t anchorIdx = (warmup == 0) ? 0 : warmup - 1;
    summary.MeasuredLaunches = summary.Launches - 1 - anchorIdx;
    const Clock::time_point anchor = m_Launches[anchorIdx].Time;
    Clock::time_point last = anchor;
    for (size_t i = anchorIdx + 1; i < m_Launches.size(); ++i) {
      last = std::max(last, m_Launches[i].Time);
    }
    summary.WindowSec = ToSeconds(last - anchor);
    summary.HasWindow = summary.MeasuredLaunches > 0 && summary.WindowSec > 0.0;
  }
  summary.Commands = m_Commands.load(std::memory_order_relaxed);
  if (summary.Commands > 0 && m_Started.load(std::memory_order_relaxed)) {
    const Clock::time_point lastEnd(
        Clock::duration(m_LastCommandEnd.load(std::memory_order_relaxed)));
    summary.CommandsSec = lastEnd > m_StartTime ? ToSeconds(lastEnd - m_StartTime) : 0.0;
  }
  return summary;
}

} // namespace gits::opencl
