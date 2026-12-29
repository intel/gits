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

// Waits for the call that returned at this point of the stream, if the replay runs it in a
// thread of its own, and gives the layers its command before the marker
// (BlockingCallReturnedCommand, BlockingCallService::Returned).
class BlockingCallReturnedRunner : public CommandRunnerBase {
public:
  BlockingCallReturnedRunner() : CommandRunnerBase("BlockingCallReturnedCommand") {}
  void Run() override;

protected:
  void DecodeFrom(DecodeCursor& data) override {
    Decode(data, command);
  }

private:
  BlockingCallReturnedCommand command;
};

} // namespace gits::levelzero
