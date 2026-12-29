// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <memory>

namespace gits {

class TraceFiles;

namespace levelzero {

class TraceLayer;

// Opens the trace files when the configuration asks for a trace (Common.Shared.Trace) and
// creates the layer that writes the Level Zero commands to them. The recorder and the
// player both use it, so a recorded call and the command read back from the stream are
// traced by the same code.
class TraceLayerGroup {
public:
  TraceLayerGroup();
  ~TraceLayerGroup();

  // The layer created by CreateLayer() is registered as a Pre layer only if TracesPreCalls()
  // and as a Post layer only if TracesPostCalls().
  bool TracesPreCalls() const;
  bool TracesPostCalls() const;
  std::unique_ptr<TraceLayer> CreateLayer();

  // Writes out what the trace files hold in their buffers. Other threads may still trace
  // while it runs.
  void Flush();

private:
  std::shared_ptr<TraceFiles> m_Files;
  bool m_Flush{};
};

} // namespace levelzero
} // namespace gits
