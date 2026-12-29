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

// Runs what the host wrote to an allocation of host or shared memory (MemoryUpdateCommand).
// The player does not map the memory of a stream to the replay yet, so when it executes
// commands, the runner throws.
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
