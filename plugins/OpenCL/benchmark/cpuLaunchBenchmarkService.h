// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <ostream>
#include <vector>

namespace gits::opencl {

struct LaunchBenchmarkSummary {
  size_t Launches{};
  // Whether there are launches after the warm-up, and how many and how long they took.
  bool HasWindow{};
  size_t MeasuredLaunches{};
  double WindowSec{};
  uint64_t Commands{};
  // From the start of the first command to the end of the last.
  double CommandsSec{};
};

// Measures the CPU time between kernel launches and the time of all commands. The launches are
// in the order of their command keys, which is the order of the stream, so launch N is the N-th
// launch of the stream (launchNumbering.h). The time of a launch runs from the return of the
// enqueue of the launch before it in the stream, and for the first launch from the start of the
// first command, to the return of its own enqueue; it is 0 for a launch that returned first, as
// calls of several threads overlap. The service is given the time of each event, and may be
// called from any thread, in any order.
class CpuLaunchBenchmarkService {
public:
  using Clock = std::chrono::steady_clock;

  explicit CpuLaunchBenchmarkService(unsigned warmupLaunches) : m_WarmupLaunches(warmupLaunches) {}
  CpuLaunchBenchmarkService(const CpuLaunchBenchmarkService&) = delete;
  CpuLaunchBenchmarkService& operator=(const CpuLaunchBenchmarkService&) = delete;

  bool HasStarted() const {
    return m_Started.load(std::memory_order_acquire);
  }
  // Only the first call counts.
  void OnStart(Clock::time_point time);
  void OnCommandEnd(Clock::time_point time);
  // The return of the enqueue of the launch with the command key `key`.
  void OnLaunchEnqueued(uint64_t key, Clock::time_point time);

  // CSV with one row per launch, Launch#,Time[sec].
  void WriteLaunchTimes(std::ostream& stream);
  // The launch rate is over the launches after the first WarmupLaunches ones, from the return
  // of the last warm-up launch to the latest return of a launch after it.
  LaunchBenchmarkSummary GetSummary();

private:
  struct LaunchEnqueued {
    uint64_t Key{};
    Clock::time_point Time{};
  };

  const unsigned m_WarmupLaunches;
  std::atomic<bool> m_Started{false};
  std::atomic<uint64_t> m_Commands{0};
  // The latest end of a command, as Clock::time_point::time_since_epoch().count().
  std::atomic<Clock::rep> m_LastCommandEnd{0};
  // Guards what follows it.
  std::mutex m_Mutex;
  Clock::time_point m_StartTime{};
  // In the order of the keys.
  std::vector<LaunchEnqueued> m_Launches;
};

} // namespace gits::opencl
