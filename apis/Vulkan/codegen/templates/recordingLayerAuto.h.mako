// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${header}

#pragma once

#include "layerAuto.h"
#include "commandsAuto.h"
#include "commandsCustom.h"
#include "commandCodersAuto.h"
#include "subcaptureRecorder.h"
#include "subcaptureRange.h"
#include "stateTrackingService.h"
#include "objectState.h"

#include <vector>

namespace gits {
namespace vulkan {

class RecordingLayer : public Layer {
public:
  RecordingLayer(SubcaptureRecorder& recorder,
                 SubcaptureRange& range,
                 StateTrackingService* stateTracking = nullptr)
      : Layer("Recording"), m_Recorder(recorder), m_Range(range),
        m_StateTracking(stateTracking) {}
  ~RecordingLayer();

  RecordingLayer(const RecordingLayer&) = delete;
  RecordingLayer& operator=(const RecordingLayer&) = delete;

  // Custom-handled commands (implemented in recordingLayerCustom.cpp).
  void Post(CreateWindowMetaCommand& command) override;
  void Post(MappedDataMetaCommand& command) override;
  void Post(ImportedHandleMetaCommand& command) override;
  void Post(vkQueuePresentKHRCommand& command) override;

  // Auto-generated Post overrides for every other Vulkan command.
  % for command in commands:
  <% define = get_define(command.platform) %>\
  % if define:
#ifdef ${define}
  % endif
  % if command.name not in recording_layer_custom_commands and command.name not in recording_layer_pre_only_commands:
  void Post(${command.name}Command& command) override;
  % endif
  % if command.name in recording_layer_pre_only_commands:
  void Pre(${command.name}Command& command) override;
  % endif
  % if define:
#endif
  % endif
  % endfor

private:
  // Encode a vkCmd* command into the owning command buffer's recorded-commands
  // log so it can be re-emitted verbatim during state restore.  Called when
  // !m_Range.InRange() and the command buffer is still in recording state.
  template <typename TCommand>
  void TrackCmdBuffer(const TCommand& cmd) {
    if (!m_StateTracking) {
      return;
    }
    auto* state = m_StateTracking->GetState<CommandBufferState>(cmd.m_commandBuffer.Key);
    if (!state || !state->IsRecording) {
      return;
    }
    uint32_t sz = GetSize(cmd);
    std::vector<char> buf(sz);
    Encode(cmd, buf.data());
    state->RecordedCommandIds.push_back(static_cast<CommandId>(cmd.GetId()));
    state->RecordedCommands.push_back(std::move(buf));
  }

  void AddCmdBufferDependencies(uint64_t commandBufferKey, const std::vector<uint64_t>& keys) {
    if (!m_StateTracking) {
      return;
    }
    auto* state = m_StateTracking->GetState<CommandBufferState>(commandBufferKey);
    if (!state || !state->IsRecording) {
      return;
    }
    // No dedupe, a search per key is quadratic on long command buffers.
    for (uint64_t key : keys) {
      if (key) {
        state->DependencyKeys.push_back(key);
      }
    }
  }

  SubcaptureRecorder& m_Recorder;
  SubcaptureRange& m_Range;
  StateTrackingService* m_StateTracking;
  // Tracks whether the frame that just ended was inside the capture range.
  // Needed because SubcaptureLayer fires before RecordingLayer in the post-
  // layer order and has already advanced m_CurrentFrame via FrameEnd() by the
  // time RecordingLayer::Post(vkQueuePresentKHR) runs.
  bool m_WasInRange{false};
  // Restore drains the submits up to this key, they are not in the subcapture.
  uint64_t m_LastPreRangeSubmitKey{};
};

} // namespace vulkan
} // namespace gits
