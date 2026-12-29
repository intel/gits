// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <string>

namespace gits::levelzero {

struct BenchmarkConfig {
  // The CSV file with the time of each launch.
  std::string Output{"benchmark.csv"};
  // Number of leading launches excluded from the launch rate (warm-up).
  unsigned WarmupLaunches{3};
  bool IsCapture{};
  // Whether the recorder writes a stream (Common.Recorder.Enabled).
  bool IsRecording{};
};

} // namespace gits::levelzero
