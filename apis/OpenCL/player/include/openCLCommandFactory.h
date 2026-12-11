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

namespace gits::opencl {

// Creates the runners of the OpenCL commands of a stream. CreateCommand is generated (see
// codegen/templates/openCLCommandFactoryAuto.cpp.mako).
class OpenCLCommandFactory : public stream::CommandFactory {
public:
  stream::CommandRunner* CreateCommand(unsigned id) override;
  void CreatePlayer() override;
};

} // namespace gits::opencl
