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

namespace gits::levelzero {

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
// launch of the stream. The time of a launch runs from the return of the append of the launch
// before it in the stream, and for the first launch from the start of the first command, to the
// return of its own append; it is 0 for a launch that returned first, as calls of several
// threads overlap. The service is given the time of each event, and may be called from any
// thread, in any order.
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
  // The end of a command other than a launch.
  void OnCommandEnd(Clock::time_point time);
  // Counts the launch with command key `key` and the end of its command together.
  void OnLaunchAppended(uint64_t key, Clock::time_point time);

  bool Stopped() const {
    return m_Stopped.load(std::memory_order_acquire);
  }
  // Ends the measurement. No event counts after it, also not one of a call that began before,
  // so that the launch times and the summary are of the same launches.
  void Stop();

  // CSV with one row per launch, Launch#,Time[sec].
  void WriteLaunchTimes(std::ostream& stream);
  // The launch rate is over the launches after the first WarmupLaunches ones, from the return
  // of the last warm-up launch to the latest return of a launch after it.
  LaunchBenchmarkSummary GetSummary();

private:
  void RecordCommandEndLocked(Clock::time_point time);

  struct LaunchAppended {
    uint64_t Key{};
    Clock::time_point Time{};
  };

  const unsigned m_WarmupLaunches;
  std::atomic<bool> m_Started{false};
  // Set under m_Mutex.
  std::atomic<bool> m_Stopped{false};
  // Guards what follows it.
  std::mutex m_Mutex;
  uint64_t m_Commands{};
  Clock::time_point m_LastCommandEnd{};
  Clock::time_point m_StartTime{};
  // In the order of the keys.
  std::vector<LaunchAppended> m_Launches;
};

} // namespace gits::levelzero
