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

// Runs the marker a stream has for a call of a command that was not enabled for capture.
// The stream holds the name of the command and none of its arguments, so there is nothing
// to call: the marker goes through the layers, and the player warns once per name.
class UnsupportedCommandRunner : public CommandRunnerBase {
public:
  UnsupportedCommandRunner() : CommandRunnerBase("UnsupportedCommand") {}
  void Run() override;

protected:
  void DecodeFrom(DecodeCursor& data) override {
    Decode(data, command);
  }

private:
  UnsupportedCommand command;
};

} // namespace gits::levelzero
