// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "baseCommon.h"

#include <nlohmann/json.hpp>

#include <filesystem>
#include <string>

namespace gits::gui {

// Where a run came from, as Studio knew it when the client attached. Owned
// values only, so it can outlive the stream Studio has loaded and be handed
// to a worker thread.
struct RtsrRunContext {
  // Studio mode: PLAYBACK is a stream being replayed, anything else a live
  // application.
  GitsAction Action{GitsAction::PLAYBACK};
  // The stream in Stream mode, the captured application in Live mode.
  std::filesystem::path Source;

  // The three below describe the stream, and are empty in Live mode or when
  // Studio could not read the stream's header.
  std::string RecorderVersion;
  std::string StreamApi;
  std::string Compression;

  // What the recorder noted about the machine the stream was recorded on,
  // limited to the fields that say which hardware and system it was. Null when
  // the stream carries none. Never the full diagnostics, which also hold the
  // command line, registry keys and machine identifiers.
  nlohmann::ordered_json Environment;
};

// Reads Studio's context. UI thread only.
RtsrRunContext CaptureRunContext();

} // namespace gits::gui
