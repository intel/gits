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

namespace gits::levelzero {

// Writes the bytes of `command` to the memory of the replay, with the addresses they hold
// translated. Throws for an update the replay cannot write.
void UpdateMemory(const MemoryUpdateCommand& command);

// Writes what the host wrote to host or shared memory, or to host memory the application did
// not allocate through Level Zero, to that memory in the replay (MemoryUpdateCommand), with
// the addresses it holds translated (AllocationMapService::TranslateStoredAddresses).
class MemoryUpdateRunner : public CommandRunnerBase {
public:
  MemoryUpdateRunner() : CommandRunnerBase("MemoryUpdateCommand") {}
  void Run() override;

protected:
  void DecodeFrom(DecodeCursor& data) override {
    Decode(data, command);
  }

private:
  MemoryUpdateCommand command;
};

} // namespace gits::levelzero
