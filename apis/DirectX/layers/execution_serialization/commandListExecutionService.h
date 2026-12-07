// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once
#include "arguments.h"

#include "command.h"
#include "commandSerializer.h"
#include "executionSerializationRecorder.h"
#include "gpuExecutionTracker.h"
#include "keyUtils.h"

#include <optional>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <d3d12.h>

namespace gits {
namespace DirectX {

class CpuDescriptorsService;

class CommandListExecutionService {
public:
  CommandListExecutionService(ExecutionSerializationRecorder& recorder,
                              CpuDescriptorsService& cpuDescriptorsService);
  void CommandListCommand(ObjectKey commandListKey, const Command& command);
  void ExecuteCommandLists(CommandKey callKey,
                           ObjectKey commandQueueKey,
                           std::vector<ObjectKey>& commandListKeys);
  void CreateCommandList(ObjectKey commandListKey, ObjectKey allocatorKey);
  void CommandListReset(CommandKey commandKey, ObjectKey commandListKey, ObjectKey allocatorKey);
  void CommandQueueWait(CommandKey callKey,
                        ObjectKey commandQueueKey,
                        ObjectKey fenceKey,
                        UINT64 fenceValue);
  void CommandQueueSignal(CommandKey callKey,
                          ObjectKey commandQueueKey,
                          ObjectKey fenceKey,
                          UINT64 fenceValue);
  void FenceSignal(CommandKey callKey, ObjectKey fenceKey, UINT64 fenceValue);
  void CreateCommandQueue(ObjectKey deviceKey, ObjectKey commandQueueKey);
  // DirectStorage commands are recorded in queue order. Fence waits and signals, and the commands
  // enqueued after a wait, take effect at Submit.
  void DirectStorageQueueCommand(ObjectKey queueKey, const Command& command);
  void DirectStorageQueueWait(ObjectKey queueKey,
                              ObjectKey fenceKey,
                              UINT64 fenceValue,
                              const Command& command);
  void DirectStorageQueueSignal(ObjectKey queueKey,
                                ObjectKey fenceKey,
                                UINT64 fenceValue,
                                const Command& command);
  void DirectStorageQueueSubmit(ObjectKey queueKey, const Command& command);
  void WarnUnsubmittedDirectStorageWork();
  CommandKey GetUniqueCommandKey() {
    return ++m_RestoreCommandKey;
  };
  ObjectKey GetUniqueObjectKey() {
    return ++m_RestoreObjectKey;
  };

private:
  bool m_CommandListsSeparated{true};
  struct CommandList {
    ObjectKey CommandListKey{};
    bool Reset{};
    std::vector<std::unique_ptr<stream::CommandSerializer>> Commands;
  };

  struct Execute : public GpuExecutionTracker::Executable {
    std::vector<CommandList> CommandLists;
  };

  struct DirectStorageExecute : public GpuExecutionTracker::Executable {
    std::unique_ptr<stream::CommandSerializer> Command;
    std::optional<GpuExecutionTracker::TrackedFence> Signal;
  };

  void ExecuteReadyExecutables();
  void ExecuteExecutable(Execute& executeCommandLists);
  void ExecuteDirectStorage(DirectStorageExecute& execute);

  ExecutionSerializationRecorder& m_Recorder;
  CpuDescriptorsService& m_CpuDescriptorsService;
  GpuExecutionTracker m_ExecutionTracker;
  std::unordered_map<ObjectKey, CommandList> m_CommandListsByKey;
  // DirectStorage queues with an unsubmitted fence wait.
  std::unordered_set<ObjectKey> m_GatedDirectStorageQueues;
  std::unordered_map<ObjectKey, ObjectKey> m_DeviceByCommandQueue;
  std::unordered_map<ObjectKey, std::pair<ObjectKey, UINT64>> m_FenceByCommandQueue;
  std::unordered_map<ObjectKey, ObjectKey> m_CommandListCreationAllocators;
  CommandKey m_RestoreCommandKey{EXECUTION_SERIALIZATION_KEY_MASK};
  ObjectKey m_RestoreObjectKey{EXECUTION_SERIALIZATION_KEY_MASK};
};

} // namespace DirectX
} // namespace gits
