// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "frameLoopLayerGroup.h"
#include "frameLoopLayer.h"
#include "commandListRecordingLayerAuto.h"
#include "objectCreationLayerAuto.h"
#include "frameLoopAnalysisLayer.h"
#include "frameLoop.h"
#include "configurator.h"
#include "log.h"

namespace gits {
namespace DirectX {

void FrameLoopLayerGroup::LoadLayers() {
  const Configuration& config = Configurator::Get();
  if (!config.common.player.loop.enabled || !config.common.player.execute) {
    return;
  }

  if (stream::FrameLoopAnalysisExists()) {
    // A single iteration plays the stream normally.
    if (stream::GetFrameLoopIterations() != 1) {
      auto frameLoopLayer = std::make_unique<FrameLoopLayer>();
      FrameLoopLayer* layer = frameLoopLayer.get();
      AddLayer(std::make_unique<CommandListRecordingLayer>(layer->GetCommandListRecordings()));
      AddLayer(std::make_unique<ObjectCreationLayer>(
          [layer](ObjectKey key, IUnknown* object) { layer->OnObjectCreated(key, object); }));
      AddLayer(std::move(frameLoopLayer));
    }
  } else {
    LOG_INFO << "Frame loop analysis: the stream is played once to write "
             << stream::GetFrameLoopAnalysisPath().string();
    AddLayer(std::make_unique<FrameLoopAnalysisLayer>());
  }
}

} // namespace DirectX
} // namespace gits
