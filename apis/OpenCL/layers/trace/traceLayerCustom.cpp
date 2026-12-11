// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "traceLayerAuto.h"

// The trace of the commands that are written by hand (see commandsCustom.h).

namespace gits::opencl {

namespace {

void PrintUnsupportedCommand(FastOStream& stream,
                             std::mutex& mutex,
                             bool flush,
                             const UnsupportedCommand& command) {
  CommandPrinter printer(stream, mutex, command, "UnsupportedCommand");
  printer.AddText(command.m_Name);
  printer.Finish(flush);
}

// Prints the key of the enqueue whose call returned.
void PrintBlockingCallReturnedCommand(FastOStream& stream,
                                      std::mutex& mutex,
                                      bool flush,
                                      const BlockingCallReturnedCommand& command) {
  CommandPrinter printer(stream, mutex, command, "BlockingCallReturnedCommand");
  printer.AddNumber(command.m_CallKey);
  printer.Finish(flush);
}

} // namespace

void TraceLayer::Pre(UnsupportedCommand& command) {
  PrintUnsupportedCommand(m_PreStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Post(UnsupportedCommand& command) {
  PrintUnsupportedCommand(m_PostStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Pre(BlockingCallReturnedCommand& command) {
  PrintBlockingCallReturnedCommand(m_PreStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Post(BlockingCallReturnedCommand& command) {
  PrintBlockingCallReturnedCommand(m_PostStream, m_Mutex, m_Flush, command);
}

} // namespace gits::opencl
