// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "frameLoop.h"
#include "configurator.h"
#include "log.h"

#include <algorithm>
#include <charconv>
#include <cstdlib>
#include <string>
#include <system_error>

namespace gits {
namespace stream {

namespace {

bool ParseFrame(const char* begin, const char* end, unsigned& frame) {
  if (begin == end || *begin < '0' || *begin > '9') {
    return false;
  }
  auto [ptr, ec] = std::from_chars(begin, end, frame);
  return ec == std::errc() && ptr == end;
}

} // namespace

FrameLoopRange GetFrameLoopRange() {
  const std::string& frames = Configurator::Get().common.player.loop.frames;
  const char* begin = frames.data();
  const char* end = frames.data() + frames.size();
  const char* dash = std::find(begin, end, '-');

  FrameLoopRange range{};
  bool valid = ParseFrame(begin, dash, range.StartFrame);
  if (valid) {
    range.EndFrame = range.StartFrame;
    if (dash != end) {
      valid = ParseFrame(dash + 1, end, range.EndFrame);
    }
  }
  if (!valid) {
    LOG_ERROR << "Frame loop: invalid Common.Player.Loop.Frames '" << frames
              << "', expected 'S' or 'S-E' with frames numbered from 1, for example '2' or '2-5'";
    exit(EXIT_FAILURE);
  }
  if (range.StartFrame < 2) {
    LOG_ERROR << "Frame loop: the range must start at frame 2 or later, frame 1 creates the "
                 "objects the range uses (Common.Player.Loop.Frames '"
              << frames << "')";
    exit(EXIT_FAILURE);
  }
  if (range.EndFrame < range.StartFrame) {
    LOG_ERROR << "Frame loop: the range ends at frame " << range.EndFrame
              << ", before its start frame " << range.StartFrame << " (Common.Player.Loop.Frames '"
              << frames << "')";
    exit(EXIT_FAILURE);
  }
  return range;
}

unsigned GetFrameLoopIterations() {
  return Configurator::Get().common.player.loop.iterations;
}

std::filesystem::path GetFrameLoopAnalysisPath() {
  return Configurator::Get().common.player.streamDir / "frameLoopAnalysis.txt";
}

bool FrameLoopAnalysisExists() {
  std::error_code ec;
  return std::filesystem::exists(GetFrameLoopAnalysisPath(), ec);
}

} // namespace stream
} // namespace gits
