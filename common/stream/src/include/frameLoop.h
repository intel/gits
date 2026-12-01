// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <filesystem>

namespace gits {
namespace stream {

// Frame range replayed in a loop, frames numbered from 1. Frame N holds the commands after the
// frame end of frame N - 1, up to and including the frame end of frame N.
struct FrameLoopRange {
  unsigned StartFrame{};
  unsigned EndFrame{};
};

// Parses Common.Player.Loop.Frames: 'S' or 'S-E', with S >= 2 and E >= S. Logs an error and exits
// the process if the value is invalid.
FrameLoopRange GetFrameLoopRange();

// Common.Player.Loop.Iterations: how many times the range is played before playback continues
// after it. 0 repeats the range until playback stops.
unsigned GetFrameLoopIterations();

// The frame loop analysis file, next to the played stream. A run with the frame loop enabled
// writes it if it does not exist, and loops if it does.
std::filesystem::path GetFrameLoopAnalysisPath();
bool FrameLoopAnalysisExists();

} // namespace stream
} // namespace gits
