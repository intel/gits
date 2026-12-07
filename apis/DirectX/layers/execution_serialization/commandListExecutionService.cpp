// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandListExecutionService.h"
#include "arguments.h"
#include "commandsAuto.h"
#include "commandSerializersAuto.h"
#include "commandSerializersFactory.h"
#include "cpuDescriptorsService.h"
#include "configurator.h"
#include "log.h"

#include <filesystem>

namespace gits {
namespace DirectX {

CommandListExecutionService::CommandListExecutionService(
    ExecutionSerializationRecorder& recorder, CpuDescriptorsService& cpuDescriptorsService)
    : m_Recorder(recorder), m_CpuDescriptorsService(cpuDescriptorsService) {
  if (Configurator::Get().common.player.subcapture.directx.executionSerializationNonSeparated) {
    m_CommandListsSeparated = false;
  }
}

void CommandListExecutionService::CommandListCommand(ObjectKey commandListKey,
                                                     const Command& command) {
  CommandList& commandList = m_CommandListsByKey[commandListKey];
  commandList.CommandListKey = commandListKey;
  commandList.Commands.push_back(createCommandSerializer(&command));
}

void CommandListExecutionService::ExecuteCommandLists(CommandKey callKey,
                                                      ObjectKey commandQueueKey,
                                                      std::vector<ObjectKey>& commandListKeys) {
  Execute* execute = new Execute();
  for (ObjectKey commandListKey : commandListKeys) {
    auto it = m_CommandListsByKey.find(commandListKey);
    if (it != m_CommandListsByKey.end()) {
      execute->CommandLists.push_back(std::move(it->second));
      m_CommandListsByKey.erase(commandListKey);
    }
  }
  m_ExecutionTracker.Execute(callKey, commandQueueKey, execute);
  ExecuteReadyExecutables();
}

void CommandListExecutionService::CreateCommandList(ObjectKey commandListKey,
                                                    ObjectKey allocatorKey) {
  m_CommandListCreationAllocators[commandListKey] = allocatorKey;
  {
    ID3D12GraphicsCommandListCloseCommand closeCommand;
    closeCommand.Key = GetUniqueCommandKey();
    closeCommand.m_Object.Key = commandListKey;
    m_Recorder.Record(ID3D12GraphicsCommandListCloseSerializer(closeCommand));
  }
}

void CommandListExecutionService::CommandListReset(CommandKey commandKey,
                                                   ObjectKey commandListKey,
                                                   ObjectKey allocatorKey) {
  CommandList& commandList = m_CommandListsByKey[commandListKey];
  commandList.Commands.clear();
  commandList.Reset = true;
}

void CommandListExecutionService::CommandQueueWait(CommandKey callKey,
                                                   ObjectKey commandQueueKey,
                                                   ObjectKey fenceKey,
                                                   UINT64 fenceValue) {
  m_ExecutionTracker.CommandQueueWait(callKey, commandQueueKey, fenceKey, fenceValue);
}

void CommandListExecutionService::CommandQueueSignal(CommandKey callKey,
                                                     ObjectKey commandQueueKey,
                                                     ObjectKey fenceKey,
                                                     UINT64 fenceValue) {
  m_ExecutionTracker.CommandQueueSignal(callKey, commandQueueKey, fenceKey, fenceValue);
  ExecuteReadyExecutables();
}

void CommandListExecutionService::FenceSignal(CommandKey callKey,
                                              ObjectKey fenceKey,
                                              UINT64 fenceValue) {
  m_ExecutionTracker.FenceSignal(callKey, fenceKey, fenceValue);
  ExecuteReadyExecutables();
}

void CommandListExecutionService::CreateCommandQueue(ObjectKey deviceKey,
                                                     ObjectKey commandQueueKey) {
  m_DeviceByCommandQueue[commandQueueKey] = deviceKey;
}

void CommandListExecutionService::DirectStorageQueueCommand(ObjectKey queueKey,
                                                            const Command& command) {
  auto* execute = new DirectStorageExecute();
  execute->Command = createCommandSerializer(&command);
  if (m_GatedDirectStorageQueues.contains(queueKey)) {
    m_ExecutionTracker.DirectStorageQueueExecute(command.Key, queueKey, execute);
  } else {
    m_ExecutionTracker.Execute(command.Key, queueKey, execute);
    ExecuteReadyExecutables();
  }
}

void CommandListExecutionService::DirectStorageQueueWait(ObjectKey queueKey,
                                                         ObjectKey fenceKey,
                                                         UINT64 fenceValue,
                                                         const Command& command) {
  m_ExecutionTracker.DirectStorageQueueWait(command.Key, queueKey, fenceKey, fenceValue);
  m_GatedDirectStorageQueues.insert(queueKey);
  DirectStorageQueueCommand(queueKey, command);
}

void CommandListExecutionService::DirectStorageQueueSignal(ObjectKey queueKey,
                                                           ObjectKey fenceKey,
                                                           UINT64 fenceValue,
                                                           const Command& command) {
  DirectStorageQueueCommand(queueKey, command);

  auto* wait = new DirectStorageExecute();
  wait->Signal = GpuExecutionTracker::TrackedFence{fenceKey, fenceValue};
  m_ExecutionTracker.DirectStorageQueueExecute(command.Key, queueKey, wait);
  m_ExecutionTracker.DirectStorageQueueSignal(command.Key, queueKey, fenceKey, fenceValue);
}

void CommandListExecutionService::DirectStorageQueueSubmit(ObjectKey queueKey,
                                                           const Command& command) {
  auto* execute = new DirectStorageExecute();
  execute->Command = createCommandSerializer(&command);
  m_ExecutionTracker.DirectStorageQueueExecute(command.Key, queueKey, execute);
  m_GatedDirectStorageQueues.erase(queueKey);
  m_ExecutionTracker.DirectStorageQueueSubmit(queueKey);
  ExecuteReadyExecutables();
}

void CommandListExecutionService::WarnUnsubmittedDirectStorageWork() {
  for (const auto& [queueKey, events] : m_ExecutionTracker.GetUnsubmittedDirectStorageEvents()) {
    LOG_WARNING << "Execution serialization - DirectStorage queue O" << queueKey
                << " has commands without IDStorageQueue::Submit at the end of the range. "
                   "They and the work waiting for them are not serialized";
  }
}

void CommandListExecutionService::ExecuteDirectStorage(DirectStorageExecute& execute) {
  if (execute.Command) {
    m_Recorder.Record(*execute.Command);
  }
  if (!execute.Signal) {
    return;
  }
  // Submit and wait for the signal on the CPU before recording work that depends on it.
  IDStorageQueueSubmitCommand submit;
  submit.Key = GetUniqueCommandKey();
  submit.m_Object.Key = execute.CommandQueueKey;
  m_Recorder.Record(IDStorageQueueSubmitSerializer(submit));

  ID3D12FenceGetCompletedValueCommand getCompletedValue;
  getCompletedValue.Key = GetUniqueCommandKey();
  getCompletedValue.m_Object.Key = execute.Signal->Key;
  getCompletedValue.m_Result.Value = execute.Signal->Value;
  m_Recorder.Record(ID3D12FenceGetCompletedValueSerializer(getCompletedValue));
}

void CommandListExecutionService::ExecuteReadyExecutables() {
  std::vector<GpuExecutionTracker::Executable*>& executables =
      m_ExecutionTracker.GetReadyExecutables();
  for (GpuExecutionTracker::Executable* executable : executables) {
    if (auto* directStorage = dynamic_cast<DirectStorageExecute*>(executable)) {
      ExecuteDirectStorage(*directStorage);
    } else {
      ExecuteExecutable(*static_cast<Execute*>(executable));
    }
    delete executable;
  }
  executables.clear();
}

void CommandListExecutionService::ExecuteExecutable(Execute& executable) {
  ObjectKey fenceKey{};
  auto it = m_FenceByCommandQueue.find(executable.CommandQueueKey);
  if (it == m_FenceByCommandQueue.end()) {
    fenceKey = GetUniqueObjectKey();
    m_FenceByCommandQueue[executable.CommandQueueKey].first = fenceKey;
    ObjectKey deviceKey = m_DeviceByCommandQueue[executable.CommandQueueKey];
    GITS_ASSERT(deviceKey != ObjectKey{});
    ID3D12DeviceCreateFenceCommand createFence;
    createFence.Key = GetUniqueCommandKey();
    createFence.m_Object.Key = deviceKey;
    createFence.m_InitialValue.Value = 0;
    createFence.m_Flags.Value = D3D12_FENCE_FLAG_NONE;
    createFence.m_riid.Value = IID_ID3D12Fence;
    createFence.m_ppFence.Key = fenceKey;
    m_Recorder.Record(ID3D12DeviceCreateFenceSerializer(createFence));
  } else {
    fenceKey = it->second.first;
  }

  UINT64& fenceValue = m_FenceByCommandQueue[executable.CommandQueueKey].second;
  for (CommandList& commandList : executable.CommandLists) {
    if (!commandList.Reset) {
      auto it = m_CommandListCreationAllocators.find(commandList.CommandListKey);
      if (it != m_CommandListCreationAllocators.end()) {
        ID3D12GraphicsCommandListResetCommand resetCommand;
        resetCommand.Key = GetUniqueCommandKey();
        resetCommand.m_Object.Key = commandList.CommandListKey;
        resetCommand.m_pAllocator.Key = it->second;
        m_Recorder.Record(ID3D12GraphicsCommandListResetSerializer(resetCommand));
      }
    }
    for (const auto& command : commandList.Commands) {
      m_Recorder.Record(*command);
    }
    commandList.Commands.clear();
    {
      ID3D12GraphicsCommandListCloseCommand closeCommand;
      closeCommand.Key = GetUniqueCommandKey();
      closeCommand.m_Object.Key = commandList.CommandListKey;
      m_Recorder.Record(ID3D12GraphicsCommandListCloseSerializer(closeCommand));
    }
    if (m_CommandListsSeparated) {
      {
        ID3D12CommandQueueExecuteCommandListsCommand executeCommandLists;
        executeCommandLists.Key = GetUniqueCommandKey();
        executeCommandLists.m_Object.Key = executable.CommandQueueKey;
        executeCommandLists.m_NumCommandLists.Value = 1;
        executeCommandLists.m_ppCommandLists.Value = reinterpret_cast<ID3D12CommandList**>(1);
        executeCommandLists.m_ppCommandLists.Size = 1;
        executeCommandLists.m_ppCommandLists.Keys.resize(1);
        executeCommandLists.m_ppCommandLists.Keys[0] = commandList.CommandListKey;
        m_Recorder.Record(ID3D12CommandQueueExecuteCommandListsSerializer(executeCommandLists));
      }
      {
        ID3D12CommandQueueSignalCommand commandQueueSignal;
        commandQueueSignal.Key = GetUniqueCommandKey();
        commandQueueSignal.m_Object.Key = executable.CommandQueueKey;
        commandQueueSignal.m_pFence.Key = fenceKey;
        commandQueueSignal.m_Value.Value = ++fenceValue;
        m_Recorder.Record(ID3D12CommandQueueSignalSerializer(commandQueueSignal));
      }
      {
        ID3D12FenceGetCompletedValueCommand getCompletedValue;
        getCompletedValue.Key = GetUniqueCommandKey();
        getCompletedValue.m_Object.Key = fenceKey;
        getCompletedValue.m_Result.Value = fenceValue;
        m_Recorder.Record(ID3D12FenceGetCompletedValueSerializer(getCompletedValue));
      }
    }
  }

  if (!m_CommandListsSeparated) {
    std::vector<ObjectKey> commandListKeys;
    for (CommandList& commandList : executable.CommandLists) {
      commandListKeys.push_back(commandList.CommandListKey);
    }
    {
      ID3D12CommandQueueExecuteCommandListsCommand executeCommandLists;
      executeCommandLists.Key = GetUniqueCommandKey();
      executeCommandLists.m_Object.Key = executable.CommandQueueKey;
      executeCommandLists.m_NumCommandLists.Value = commandListKeys.size();
      executeCommandLists.m_ppCommandLists.Value = reinterpret_cast<ID3D12CommandList**>(1);
      executeCommandLists.m_ppCommandLists.Size = commandListKeys.size();
      executeCommandLists.m_ppCommandLists.Keys = commandListKeys;
      m_Recorder.Record(ID3D12CommandQueueExecuteCommandListsSerializer(executeCommandLists));
    }
    {
      ID3D12CommandQueueSignalCommand commandQueueSignal;
      commandQueueSignal.Key = GetUniqueCommandKey();
      commandQueueSignal.m_Object.Key = executable.CommandQueueKey;
      commandQueueSignal.m_pFence.Key = fenceKey;
      commandQueueSignal.m_Value.Value = ++fenceValue;
      m_Recorder.Record(ID3D12CommandQueueSignalSerializer(commandQueueSignal));
    }
    {
      ID3D12FenceGetCompletedValueCommand getCompletedValue;
      getCompletedValue.Key = GetUniqueCommandKey();
      getCompletedValue.m_Object.Key = fenceKey;
      getCompletedValue.m_Result.Value = fenceValue;
      m_Recorder.Record(ID3D12FenceGetCompletedValueSerializer(getCompletedValue));
    }
  }

  std::vector<ObjectKey> commandListKeys;
  for (CommandList& commandList : executable.CommandLists) {
    commandListKeys.push_back(commandList.CommandListKey);
  }
  m_CpuDescriptorsService.ExecuteCommandLists(commandListKeys);
}

} // namespace DirectX
} // namespace gits
