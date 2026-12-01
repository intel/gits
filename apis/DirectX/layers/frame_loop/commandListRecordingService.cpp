// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandListRecordingService.h"
#include "commandSerializersFactory.h"

#include <algorithm>

namespace gits {
namespace DirectX {

void CommandListRecordingService::Add(ObjectKey commandListKey,
                                      std::unique_ptr<stream::CommandSerializer> serializer) {
  auto it = m_Recordings.find(commandListKey);
  if (it == m_Recordings.end()) {
    return;
  }
  if (!serializer) {
    // The recording cannot be replayed.
    m_Recordings.erase(it);
    return;
  }
  it->second.push_back({m_NextIndex++, std::move(serializer)});
}

void CommandListRecordingService::OnCreateCommandList(
    const ID3D12DeviceCreateCommandListCommand& c) {
  if (!Capturing() || !c.m_ppCommandList.Key) {
    return;
  }
  // A command list is created open, as if reset with the allocator and the pipeline state.
  ID3D12GraphicsCommandListResetCommand reset;
  reset.Key = c.Key;
  reset.ThreadId = c.ThreadId;
  reset.m_Object.Key = c.m_ppCommandList.Key;
  reset.m_pAllocator.Key = c.m_pCommandAllocator.Key;
  reset.m_pInitialState.Key = c.m_pInitialState.Key;
  reset.m_Result.Value = S_OK;
  m_Recordings[c.m_ppCommandList.Key].clear();
  Add(c.m_ppCommandList.Key, createCommandSerializer(&reset));
}

void CommandListRecordingService::OnCommand(ObjectKey commandListKey, const Command& c) {
  if (!Capturing() || !commandListKey) {
    return;
  }
  if (c.GetId() == CommandId::ID_ID3D12GRAPHICSCOMMANDLIST_RESET) {
    m_Recordings[commandListKey].clear();
  }
  Add(commandListKey, createCommandSerializer(&c));
}

std::vector<const stream::CommandSerializer*> CommandListRecordingService::GetCommands(
    const std::set<ObjectKey>& commandListKeys) const {
  std::vector<const RecordedCommand*> recorded;
  for (ObjectKey key : commandListKeys) {
    auto it = m_Recordings.find(key);
    if (it != m_Recordings.end()) {
      for (const RecordedCommand& command : it->second) {
        recorded.push_back(&command);
      }
    }
  }
  std::sort(recorded.begin(), recorded.end(),
            [](const RecordedCommand* a, const RecordedCommand* b) { return a->Index < b->Index; });
  std::vector<const stream::CommandSerializer*> commands;
  commands.reserve(recorded.size());
  for (const RecordedCommand* command : recorded) {
    commands.push_back(command->Serializer.get());
  }
  return commands;
}

} // namespace DirectX
} // namespace gits
