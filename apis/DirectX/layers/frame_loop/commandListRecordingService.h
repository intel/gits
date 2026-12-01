// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandsAuto.h"
#include "commandSerializer.h"

#include <climits>
#include <memory>
#include <set>
#include <unordered_map>
#include <vector>

namespace gits {
namespace DirectX {

// Keeps the commands recorded into command lists from a frame until the loop range starts, so that
// the recordings a looped range executes can be recorded again before every repeated iteration.
// A command list executed in a frame belongs to that frame, whenever it was recorded.
//
// A recording starts with a reset of the command list or with its creation, which is kept as a
// reset with the allocator and the pipeline state it was created with. Only the current recording
// of every command list is kept, so the memory used is about that of the command lists alive.
// Recordings started before the capture are not kept.
class CommandListRecordingService {
public:
  CommandListRecordingService() = default;
  CommandListRecordingService(const CommandListRecordingService&) = delete;
  CommandListRecordingService& operator=(const CommandListRecordingService&) = delete;

  // Keeps the commands of frame `frame` and later, frames numbered from 1.
  void StartCapture(unsigned frame) {
    m_CaptureStartFrame = frame;
  }
  void StopCapture() {
    m_Capturing = false;
  }

  void OnFrameEnd() {
    ++m_Frame;
  }
  void OnCreateCommandList(const ID3D12DeviceCreateCommandListCommand& c);
  // Called for every command that records into a command list, including Reset and Close.
  void OnCommand(ObjectKey commandListKey, const Command& c);

  // Whether the current recording of the command list is kept from its start.
  bool HasRecording(ObjectKey commandListKey) const {
    return m_Recordings.count(commandListKey) > 0;
  }
  // The kept commands of the command lists, in stream order.
  std::vector<const stream::CommandSerializer*> GetCommands(
      const std::set<ObjectKey>& commandListKeys) const;

private:
  bool Capturing() const {
    return m_Capturing && m_Frame >= m_CaptureStartFrame;
  }
  void Add(ObjectKey commandListKey, std::unique_ptr<stream::CommandSerializer> serializer);

  struct RecordedCommand {
    // Position in the stream, to replay the commands of several command lists in stream order.
    uint64_t Index{};
    std::unique_ptr<stream::CommandSerializer> Serializer;
  };

  unsigned m_Frame{1};
  unsigned m_CaptureStartFrame{UINT_MAX};
  bool m_Capturing{true};
  uint64_t m_NextIndex{};
  // Current recording of every command list whose recording started during the capture.
  std::unordered_map<ObjectKey, std::vector<RecordedCommand>> m_Recordings;
};

} // namespace DirectX
} // namespace gits
