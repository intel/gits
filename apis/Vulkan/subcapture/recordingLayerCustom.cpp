// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "recordingLayerAuto.h"
#include "commandSerializersAuto.h"
#include "commandSerializersCustom.h"
#include "subcaptureSession.h"

namespace gits {
namespace vulkan {

// Destructor defined here so this TU is the key function owner and the vtable
// is emitted only once (avoids MSVC LNK1163 COMDAT conflicts).
RecordingLayer::~RecordingLayer() = default;

// ---------------------------------------------------------------------------
// CreateWindowMetaCommand
// Window creation meta-commands are relevant both during state restore and
// when a new window/surface is created inside the capture range.
// ---------------------------------------------------------------------------

void RecordingLayer::Post(CreateWindowMetaCommand& command) {
  if (m_Range.InRange()) {
    m_Recorder.Record(CreateWindowMetaSerializer(command));
  }
}

// ---------------------------------------------------------------------------
// MappedDataMetaCommand
// Memory content snapshots may arrive inside the capture range when mapped
// memory is updated and flushed during the recorded frames.
// ---------------------------------------------------------------------------

void RecordingLayer::Post(MappedDataMetaCommand& command) {
  if (m_Range.InRange()) {
    m_Recorder.Record(MappedDataMetaSerializer(command));
  }
}

// ---------------------------------------------------------------------------
// ImportedHandleMetaCommand
// Precedes the import of a handle another API exported. The export keeps its
// recorded key in the subcapture, so the command is recorded as it is.
// ---------------------------------------------------------------------------

void RecordingLayer::Post(ImportedHandleMetaCommand& command) {
  if (m_Range.InRange()) {
    m_Recorder.Record(ImportedHandleMetaSerializer(command));
  }
}

// ---------------------------------------------------------------------------
// vkQueuePresentKHR
// Special handling: emit a FrameEnd marker after the present so that the
// subcapture player can detect frame boundaries.  Also drives the range state
// machine and closes the recorder once the range ends.
// ---------------------------------------------------------------------------

void RecordingLayer::Post(vkQueuePresentKHRCommand& command) {
  // SubcaptureLayer is registered before RecordingLayer in the post-layer
  // order, so by the time this function runs SubcaptureLayer has already:
  //   1. Triggered state restore (if this is the restore-point present), and
  //   2. Called FrameEnd(stateRestore) on the shared SubcaptureRange.
  // Therefore m_Range.InRange() now reflects the NEXT frame's state, not the
  // frame that just ended.  m_WasInRange holds whether the frame that just
  // ended was inside the capture range -- that is the correct guard for
  // recording the present itself. In a subcapture of OpenCL launches, a present ends no frame of
  // the range, which may have started since the last present.
  if (stream::SubcaptureSession::IsLaunchRange() ? m_Range.InRange() : m_WasInRange) {
    m_Recorder.Record(vkQueuePresentKHRSerializer(command));

    if (!IsStateRestoreKey(command.m_Key)) {
      FrameEndCommand frameEnd;
      m_Recorder.Record(FrameEndSerializer(frameEnd));
    }
  }

  // InRange() already reflects the post-FrameEnd (next-frame) state.
  bool isNowInRange = m_Range.InRange();

  if (m_WasInRange && !isNowInRange) {
    m_Recorder.FinishRecording();
  }

  m_WasInRange = isNowInRange;
}

} // namespace vulkan
} // namespace gits
