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

// Prints the address of the allocation, the keys of the UsmWriterEventCommands whose events the
// player waits for, and each region as its offset and its number of bytes.
void PrintUsmMemoryUpdateCommand(FastOStream& stream,
                                 std::mutex& mutex,
                                 bool flush,
                                 const UsmMemoryUpdateCommand& command) {
  CommandPrinter printer(stream, mutex, command, "UsmMemoryUpdateCommand");
  printer.AddPrinted([&](FastOStream& out) { PrintPointer(out, command.m_Address); });
  printer.AddPrinted([&](FastOStream& out) { PrintNumbers(out, command.m_WriterEvents); });
  printer.AddPrinted([&](FastOStream& out) {
    PrintList(out, command.m_Regions.size(), [&](size_t index) {
      const auto& region = command.m_Regions[index];
      out << '+';
      PrintPointer(out, region.Offset);
      out << ' ';
      PrintArgument(out, region.Data);
    });
  });
  printer.Finish(flush);
}

// Prints the key of the command whose event this one releases, the queue and the event.
void PrintUsmWriterEventCommand(FastOStream& stream,
                                std::mutex& mutex,
                                bool flush,
                                const UsmWriterEventCommand& command) {
  CommandPrinter printer(stream, mutex, command, "UsmWriterEventCommand");
  printer.AddNumber(command.m_Released);
  printer.Add(command.m_Queue);
  printer.Add(command.m_Event);
  printer.Finish(flush);
}

// Prints the queue, the buffer and the bytes.
void PrintBufferContentsCommand(FastOStream& stream,
                                std::mutex& mutex,
                                bool flush,
                                const BufferContentsCommand& command) {
  CommandPrinter printer(stream, mutex, command, "BufferContentsCommand");
  printer.Add(command.m_Queue);
  printer.Add(command.m_Buffer);
  printer.AddPrinted([&](FastOStream& out) { PrintArgument(out, command.m_Data); });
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

void TraceLayer::Pre(UsmMemoryUpdateCommand& command) {
  PrintUsmMemoryUpdateCommand(m_PreStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Post(UsmMemoryUpdateCommand& command) {
  PrintUsmMemoryUpdateCommand(m_PostStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Pre(UsmWriterEventCommand& command) {
  PrintUsmWriterEventCommand(m_PreStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Post(UsmWriterEventCommand& command) {
  PrintUsmWriterEventCommand(m_PostStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Pre(BufferContentsCommand& command) {
  PrintBufferContentsCommand(m_PreStream, m_Mutex, m_Flush, command);
}

void TraceLayer::Post(BufferContentsCommand& command) {
  PrintBufferContentsCommand(m_PostStream, m_Mutex, m_Flush, command);
}

} // namespace gits::opencl
