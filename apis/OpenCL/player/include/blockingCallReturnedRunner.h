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

// Runs the marker of where a blocking call of an enqueue returned: waits for the command the
// runner of the enqueue gave to the driver without blocking and finishes it (see
// blockingCallService.h), then gives the marker to the layers.
class BlockingCallReturnedRunner : public CommandRunnerBase {
public:
  BlockingCallReturnedRunner() : CommandRunnerBase("BlockingCallReturnedCommand") {}
  void Run() override;

protected:
  void DecodeFrom(const char* data) override {
    Decode(data, command);
  }

  std::optional<BlockingCallService::Call> ReturnedCall() const override {
    return BlockingCallService::Call{command.m_ThreadId, command.m_CallKey};
  }

private:
  BlockingCallReturnedCommand command;
};

} // namespace gits::opencl
