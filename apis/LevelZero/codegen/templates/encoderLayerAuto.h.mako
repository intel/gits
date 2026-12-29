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

namespace gits::levelzero {

class CaptureManager;

class EncoderLayer : public Layer {
public:
  explicit EncoderLayer(CaptureManager& manager) : Layer("Encoder"), m_Manager(manager) {}

% for cmd in commands:
  void Post(${cmd.name}Command& command) override;
% endfor
  void Post(UnsupportedCommand& command) override;

private:
  CaptureManager& m_Manager;
};

} // namespace gits::levelzero
