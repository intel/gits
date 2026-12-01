// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerGroup.h"

namespace gits {
namespace DirectX {

// With Common.Player.Loop.Enabled, adds FrameLoopAnalysisLayer if the stream has no frame loop
// analysis file yet, and FrameLoopLayer and CommandListRecordingLayer and ObjectCreationLayer,
// which feed it, if it has one.
class FrameLoopLayerGroup : public LayerGroup {
public:
  FrameLoopLayerGroup() = default;
  ~FrameLoopLayerGroup() override = default;

  void LoadLayers() override;
};

} // namespace DirectX
} // namespace gits
