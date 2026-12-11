// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <cstdint>
#include <optional>
#include <string>

namespace gits::opencl {

// The launches a subcapture keeps (Common.Player.Subcapture.OpenCL.Launches): "N" or "N-M",
// numbered from 1 as launchNumbering.h numbers them, both ends included.
struct LaunchRange {
  uint64_t First{};
  uint64_t Last{};

  // Throws std::invalid_argument, naming the option, for a text that is not such a range.
  static LaunchRange Parse(const std::string& text);

  bool Contains(uint64_t launch) const {
    return launch >= First && launch <= Last;
  }
};

// What the subcapture of the OpenCL commands of a stream depends on.
struct SubcaptureSettings {
  // Common.Player.Subcapture.Enabled, .Frames and .OpenCL.Launches.
  bool Enabled{};
  std::string Frames;
  std::string Launches;
  // Common.Player.Execute.
  bool Execute{};
  // Whether the stream holds the commands of another API besides OpenCL.
  bool OtherApis{};
};

// The range of launches to subcapture; none when subcapture is off. Throws
// std::invalid_argument, naming the options, for a subcapture that cannot hold the OpenCL
// commands of the stream as they replay.
std::optional<LaunchRange> LaunchRangeToSubcapture(const SubcaptureSettings& settings);

} // namespace gits::opencl
