// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandRunnerBase.h"
#include "commandsCustom.h"

namespace gits::opencl {

// Writes what the host wrote to host or shared memory of unified shared memory to the
// allocation of the replay (see UsmMemoryUpdateCommand): waits for the events of the
// UsmWriterEventCommands the command names, then copies each region to the same offset in the
// allocation, with the addresses in it those of the replay. No device command uses the memory at
// that point of the stream.
class UsmMemoryUpdateRunner : public CommandRunnerBase {
public:
  UsmMemoryUpdateRunner() : CommandRunnerBase("UsmMemoryUpdateCommand") {}
  void Run() override;

protected:
  void DecodeFrom(const char* data) override {
    Decode(data, command);
  }

private:
  UsmMemoryUpdateCommand command;
};

// Holds the event of a command that may write host or shared memory of unified shared memory,
// by the key of the command, or releases it (see UsmWriterEventCommand). The runners run on one
// thread; the events still held when the stream ends are kept until the player exits.
class UsmWriterEventRunner : public CommandRunnerBase {
public:
  UsmWriterEventRunner() : CommandRunnerBase("UsmWriterEventCommand") {}
  void Run() override;

protected:
  void DecodeFrom(const char* data) override {
    Decode(data, command);
  }

private:
  UsmWriterEventCommand command;
};

} // namespace gits::opencl
