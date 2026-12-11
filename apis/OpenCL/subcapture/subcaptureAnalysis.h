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
#include <string>
#include <unordered_set>

namespace gits::opencl {

// What the analysis pass of a subcapture of launches found: the objects that existed where the
// range starts and that the range uses (memory objects, with the buffers of their sub-buffers,
// kernels, samplers, queues, events). With Common.Player.Subcapture.Optimize, the recording
// pass restores the contents of only the memory objects among them; it still creates every
// object the application holds, so every key the range takes has a handle.
//
// The analysis file holds them with `Optimize: true` and ends with `Complete: true`, which
// stream::SubcaptureSession::IsAnalysisUsable checks.
struct SubcaptureAnalysis {
  std::unordered_set<GITSKey> Used;

  // The analysis file of the subcapture of `launches` (Common.Player.Subcapture.OpenCL.Launches)
  // of the stream in `streamDir`, in the current directory.
  static std::string FileName(const std::filesystem::path& streamDir, const std::string& launches);

  // Throws std::runtime_error for a file that cannot be written.
  void Write(const std::string& fileName, const std::string& launches) const;
  // Throws std::runtime_error for a file that is not a complete analysis of `launches`.
  static SubcaptureAnalysis Read(const std::string& fileName, const std::string& launches);
};

} // namespace gits::opencl
