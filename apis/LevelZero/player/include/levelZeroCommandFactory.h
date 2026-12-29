// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandFactory.h"
#include "commandRunner.h"

namespace gits::levelzero {

// Creates the runners of the Level Zero commands of a stream. CreateCommand is generated
// (see codegen/templates/levelZeroCommandFactoryAuto.cpp.mako).
class LevelZeroCommandFactory : public stream::CommandFactory {
public:
  stream::CommandRunner* CreateCommand(unsigned id) override;
  void CreatePlayer() override;
};

} // namespace gits::levelzero
