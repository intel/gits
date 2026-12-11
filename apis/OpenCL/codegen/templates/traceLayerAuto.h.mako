// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The layer that writes the commands to the trace files (see layers/trace and
// codegen/generator_trace.py): a line per command with its key, its thread, its name, its
// arguments and its return value.

#pragma once

#include "commandPrinter.h"
#include "layerAuto.h"

#include <mutex>

namespace gits::opencl {

// Pre hooks print to preStream and Post hooks to postStream.
class TraceLayer : public Layer {
public:
  TraceLayer(FastOStream& preStream, FastOStream& postStream, std::mutex& mutex, bool flush)
      : Layer("Trace"),
        m_PreStream(preStream),
        m_PostStream(postStream),
        m_Mutex(mutex),
        m_Flush(flush) {}

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
  void Pre(${cmd.name}Command& command) override;
  void Post(${cmd.name}Command& command) override;
% endfor
% if guard:
#endif
% endif
% endfor

  // Written by hand in traceLayerCustom.cpp.
  void Pre(UnsupportedCommand& command) override;
  void Post(UnsupportedCommand& command) override;
  void Pre(BlockingCallReturnedCommand& command) override;
  void Post(BlockingCallReturnedCommand& command) override;
  void Pre(UsmMemoryUpdateCommand& command) override;
  void Post(UsmMemoryUpdateCommand& command) override;
  void Pre(UsmWriterEventCommand& command) override;
  void Post(UsmWriterEventCommand& command) override;
  void Pre(BufferContentsCommand& command) override;
  void Post(BufferContentsCommand& command) override;

private:
  FastOStream& m_PreStream;
  FastOStream& m_PostStream;
  std::mutex& m_Mutex;
  bool m_Flush;
};

} // namespace gits::opencl
