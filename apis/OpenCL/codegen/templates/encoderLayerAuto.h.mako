// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The layer that writes the commands enabled for capture to the stream. It is the last
// layer a wrapper gives its command to, after the driver returned and the command holds
// everything the stream gets of it.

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

private:
  CaptureManager& m_Manager;
};

} // namespace gits::opencl