// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <vector>

namespace gits {
namespace DirectX {

// What a frame does that matters for looping it.
struct FrameLoopFrameInfo {
  // Resources written by copies, resolves and CPU writes. Writes by shaders, render targets and
  // depth targets are not recorded; resources that allow them are always restored.
  std::set<ObjectKey> Written;
  // Cases the loop logs and continues with.
  std::set<std::string> Warnings;
  // Cases the loop cannot restore. A range containing one of them cannot be looped.
  std::set<std::string> Unsupported;
  // The earliest frame in which a command list executed in this frame was recorded, or the frame
  // itself if no command list was executed.
  unsigned RecordedFrom{};
};

// Per-frame analysis of a whole stream, written by an analysis run and read by loop runs.
// Frames[0] is frame 1.
struct FrameLoopAnalysis {
  std::vector<FrameLoopFrameInfo> Frames;
};

// Writes the analysis to a temporary file next to the stream and renames it once complete, so an
// interrupted run never leaves a file that looks valid.
class FrameLoopAnalysisWriter {
public:
  // Creates the temporary file. Logs an error and exits if the stream folder cannot be written.
  FrameLoopAnalysisWriter();
  void Write(const FrameLoopAnalysis& analysis);

private:
  std::filesystem::path m_Path;
  std::filesystem::path m_TemporaryPath;
  std::ofstream m_File;
};

// Reads the analysis of the played stream. Logs an error and exits if the file is not a valid
// analysis of this stream.
FrameLoopAnalysis ReadFrameLoopAnalysis();

} // namespace DirectX
} // namespace gits
