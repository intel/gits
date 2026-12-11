// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The layer that writes the commands to the stream: those enabled for capture and the
// markers of the others. It is the last layer a command is given to, after the driver
// returned and the command holds everything the stream gets of it.

#pragma once

#include "layerAuto.h"

namespace gits::opencl {

class CaptureManager;

class EncoderLayer : public Layer {
public:
  explicit EncoderLayer(CaptureManager& manager) : Layer("Encoder"), m_Manager(manager) {}

% for guard, group in group_by_platform_guard(commands):
% if guard:
#if ${guard}
% endif
% for cmd in group:
  void Post(${cmd.name}Command& command) override;
% endfor
% if guard:
#endif
% endif
% endfor
  void Post(UnsupportedCommand& command) override;
  void Post(BlockingCallReturnedCommand& command) override;
  void Post(UsmMemoryUpdateCommand& command) override;
  void Post(UsmWriterEventCommand& command) override;

private:
  CaptureManager& m_Manager;
};

} // namespace gits::opencl