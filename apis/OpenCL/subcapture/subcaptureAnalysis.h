// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "crossApiObjects.h"

#include <filesystem>
#include <set>
#include <string>
#include <unordered_set>

namespace gits::opencl {

// What the analysis pass of a subcapture of launches found: the objects that existed where the
// range starts and that the range uses (memory objects, with the buffers of their sub-buffers,
// kernels, samplers, queues, events). With Common.Player.Subcapture.Optimize, the recording
// pass restores the contents of only the memory objects among them; it still creates every
// object the application holds, so every key the range takes has a handle.
//
// In a stream shared with another API, it also holds the objects of that API that the range
// makes OpenCL objects of, such as an OpenGL buffer of clCreateFromGLBuffer. The recording pass
// requires them (stream::SubcaptureSession::RequireObject) before the API that owns them
// restores its state, as it tracks those commands only after the state restore.
//
// The analysis file holds them with `Optimize: true` and the range, `launches-<range>` or
// `frames-<range>`, and ends with `Complete: true`, which
// stream::SubcaptureSession::IsAnalysisUsable checks. The analysis file of a subcapture of
// frames of a stream shared with another API is named by stream::SubcaptureSession.
struct SubcaptureAnalysis {
  std::unordered_set<GITSKey> Used;
  std::set<stream::ObjectId> Imported;

  // The analysis file of the subcapture of `launches` (Common.Player.Subcapture.OpenCL.Launches)
  // of the stream in `streamDir`, in the current directory.
  static std::string FileName(const std::filesystem::path& streamDir, const std::string& launches);

  // Throws std::runtime_error for a file that cannot be written.
  void Write(const std::string& fileName, const std::string& range) const;
  // Throws std::runtime_error for a file that is not a complete analysis of `range`.
  static SubcaptureAnalysis Read(const std::string& fileName, const std::string& range);
};

} // namespace gits::opencl
