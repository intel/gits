// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "traceLayerAuto.h"

// The trace of the commands that are written by hand (see commandsCustom.h).

namespace gits::levelzero {

namespace {

// The command is printed with its own name and no arguments, since the stream holds none.
void PrintUnsupportedCommand(FastOStream& stream,
                             std::mutex& mutex,
                             bool flush,
                             const UnsupportedCommand& command) {
  CommandPrinter printer(stream, mutex, command);
  printer.Finish(flush);
}

// Prints the address of the allocation and each region as its offset and its number of
// bytes.
void PrintMemoryUpdateCommand(FastOStream& stream,
                              std::mutex& mutex,
                              bool flush,
                              const MemoryUpdateCommand& command) {
  CommandPrinter printer(stream, mutex, command);
  PrintPointer(printer.Next(), command.m_Address);
  FastOStream& out = printer.Next();
  PrintList(out, command.m_Regions.size(), [&](size_t index) {
    const auto& region = command.m_Regions[index];
    out << '+';
    PrintPointer(out, region.Offset);
    out << ' ';
    PrintByteCount(out, region.Data.size());
  });
  printer.Finish(flush);
}

// Prints the key of the call that returned.
void PrintBlockingCallReturnedCommand(FastOStream& stream,
                                      std::mutex& mutex,
                                      bool flush,
                                      const BlockingCallReturnedCommand& command) {
  CommandPrinter printer(stream, mutex, command);
  printer.Next() << command.m_CallKey;
  printer.Finish(flush);
}

} // namespace

void TraceLayer::Pre(UnsupportedCommand& command) {
  PrintUnsupportedCommand(m_PreStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Post(UnsupportedCommand& command) {
  PrintUnsupportedCommand(m_PostStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Pre(MemoryUpdateCommand& command) {
  PrintMemoryUpdateCommand(m_PreStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Post(MemoryUpdateCommand& command) {
  PrintMemoryUpdateCommand(m_PostStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Pre(BlockingCallReturnedCommand& command) {
  PrintBlockingCallReturnedCommand(m_PreStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Post(BlockingCallReturnedCommand& command) {
  PrintBlockingCallReturnedCommand(m_PostStream, m_Mutex, m_Flush, command);
}

} // namespace gits::levelzero
