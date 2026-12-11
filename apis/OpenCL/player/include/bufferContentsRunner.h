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

// Writes the contents of a buffer that the state restore of a subcapture wrote (see
// BufferContentsCommand): translates the addresses in them, creates a buffer of the replay
// with them and enqueues a copy from it to the buffer. The player releases its buffer at once;
// the copy keeps it until it completed.
class BufferContentsRunner : public CommandRunnerBase {
public:
  BufferContentsRunner() : CommandRunnerBase("BufferContentsCommand") {}
  void Run() override;

protected:
  void DecodeFrom(const char* data) override {
    Decode(data, command);
  }

private:
  BufferContentsCommand command;
};

} // namespace gits::opencl
