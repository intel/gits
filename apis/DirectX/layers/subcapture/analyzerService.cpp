// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "analyzerService.h"
#include "arguments.h"
#include "analyzerResults.h"
#include "keyUtils.h"
#include "log.h"
#include "exception.h"

#include <fstream>
#include <sstream>

namespace gits {
namespace DirectX {

AnalyzerService::AnalyzerService(SubcaptureRange& subcaptureRange,
                                 AnalyzerCommandListService& commandListService,
                                 AnalyzerRaytracingService& raytracingService,
                                 AnalyzerExecuteIndirectService& executeIndirectService,
                                 RaytracingOptimizationService& raytracingOptimizationService)
    : m_SubcaptureRange(subcaptureRange),
      m_CommandListService(commandListService),
      m_RaytracingService(raytracingService),
      m_ExecuteIndirectService(executeIndirectService),
      m_RaytracingOptimizationService(raytracingOptimizationService) {
  m_Optimize = Configurator::Get().common.player.subcapture.optimize;
}

AnalyzerService::~AnalyzerService() {
  try {
    if (m_InRange) {
      LOG_ERROR << "Subcapture analysis terminated prematurely";
      DumpAnalysisFile();
    }
  } catch (...) {
    topmost_exception_handler("AnalyzerService::~AnalyzerService");
  }
}

void AnalyzerService::NotifyObject(ObjectKey objectKey) {
  if (m_Optimize && m_InRange) {
    if (objectKey) {
      m_ObjectsForRestore.insert(objectKey);
    }
  }
}

void AnalyzerService::NotifyObjects(const std::vector<ObjectKey>& objectKeys) {
  if (m_Optimize && m_InRange) {
    for (ObjectKey key : objectKeys) {
      if (key) {
        m_ObjectsForRestore.insert(key);
      }
    }
  }
}

void AnalyzerService::CommandListCommand(ObjectKey commandListKey) {
  if (m_SubcaptureRange.CommandListSubcapture()) {
    return;
  }
  if (m_InRange) {
    commandListKey = GetLegacyPreviewObject(commandListKey);
    auto it = m_CommandListsReset.find(commandListKey);
    if (it == m_CommandListsReset.end()) {
      m_CommandListsForRestore.insert(commandListKey);
    }
  }
}

void AnalyzerService::Present(CommandKey callKey, ObjectKey swapChainKey) {
  if (m_SubcaptureRange.CommandListSubcapture()) {
    m_ObjectsForRestore.insert(swapChainKey);
    m_SubcaptureRange.FrameEnd(IsStateRestoreKey(callKey));
    return;
  }

  if (m_SubcaptureRange.IsFrameRangeStart(IsStateRestoreKey(callKey))) {
    m_InRange = true;
    m_BeforeRange = false;
    ClearReadyExecutables();
    auto addForRestore = [this](GpuExecutionTracker::QueueEvent* event) {
      std::vector<ObjectKey>& objectKeys = m_CommandQueueCommandsForRestore[event->CallKey];
      if (event->CommandQueueKey) {
        objectKeys.push_back(event->CommandQueueKey);
      }
      switch (event->Kind) {
      case GpuExecutionTracker::QueueEventKind::Execute: {
        auto* execute = static_cast<ExecuteCommandListCommand*>(event);
        for (ObjectKey commandListKey : execute->CommandListKeys) {
          m_CommandListsForRestore.insert(commandListKey);
        }
      } break;
      case GpuExecutionTracker::QueueEventKind::Signal: {
        auto* signal = static_cast<GpuExecutionTracker::SignalEvent*>(event);
        objectKeys.push_back(signal->Fence.Key);
      } break;
      case GpuExecutionTracker::QueueEventKind::Wait: {
        auto* wait = static_cast<GpuExecutionTracker::WaitEvent*>(event);
        objectKeys.push_back(wait->Fence.Key);
      } break;
      }
      delete event;
    };
    auto& queueEvents = m_GpuExecutionTracker.GetQueueEvents();
    for (auto& commandQueue : queueEvents) {
      for (GpuExecutionTracker::QueueEvent* event : commandQueue.second) {
        addForRestore(event);
      }
    }
    queueEvents.clear();
    auto& directStorageEvents = m_GpuExecutionTracker.GetUnsubmittedDirectStorageEvents();
    for (auto& directStorageQueue : directStorageEvents) {
      for (GpuExecutionTracker::QueueEvent* event : directStorageQueue.second) {
        addForRestore(event);
      }
    }
    directStorageEvents.clear();
    m_SubcaptureRange.FrameEnd(IsStateRestoreKey(callKey));
    return;
  }

  m_SubcaptureRange.FrameEnd(IsStateRestoreKey(callKey));
  if (!m_SubcaptureRange.InRange() && m_InRange) {
    m_CommandListService.CommandListsRestore(m_CommandListsForRestore);
    m_InRange = false;
    DumpAnalysisFile();
  }
}

void AnalyzerService::ExecuteCommandLists(CommandKey callKey,
                                          ObjectKey commandQueueKey,
                                          std::vector<ObjectKey>& commandListKeys) {
  if (m_SubcaptureRange.CommandListSubcapture()) {
    return;
  }
  if (m_BeforeRange) {
    ClearReadyExecutables();
    if (m_GpuExecutionTracker.IsCommandQueueWaiting(commandQueueKey)) {
      ExecuteCommandListCommand* executable = new ExecuteCommandListCommand{};
      executable->CommandListKeys = commandListKeys;
      m_GpuExecutionTracker.Execute(callKey, commandQueueKey, executable);
    }
  } else if (m_InRange) {
    for (ObjectKey commandListKey : commandListKeys) {
      auto it = m_CommandListsResetBeforeExecution.find(commandListKey);
      if (it == m_CommandListsResetBeforeExecution.end()) {
        m_CommandListsForRestore.insert(commandListKey);
      }
      m_CommandListsExecuted.insert(commandListKey);
    }
  }
}

void AnalyzerService::CommandListReset(ObjectKey commandListKey,
                                       ObjectKey allocatorKey,
                                       ObjectKey initialStateKey) {
  if (m_SubcaptureRange.CommandListSubcapture()) {
    if (m_InRange) {
      m_ObjectsForRestore.insert(commandListKey);
      m_ObjectsForRestore.insert(allocatorKey);
      m_ObjectsForRestore.insert(initialStateKey);
    }
    return;
  }
  if (m_InRange) {
    auto it = m_CommandListsExecuted.find(commandListKey);
    if (it == m_CommandListsExecuted.end()) {
      m_CommandListsResetBeforeExecution.insert(commandListKey);
    }
    m_CommandListsReset.insert(commandListKey);
  }
}

void AnalyzerService::StateRestoreBegin() {
  m_StateRestore = true;
}

void AnalyzerService::StateRestoreEnd() {
  m_StateRestore = false;
}

void AnalyzerService::ExecutionStart() {
  if (m_StateRestore || m_InsideExecution) {
    return;
  }
  m_InsideExecution = true;
  if (m_SubcaptureRange.IsExecutionRangeStart()) {
    m_InRange = true;
    m_BeforeRange = false;
  }
}

void AnalyzerService::ExecutionEnd() {
  if (m_StateRestore) {
    return;
  }
  m_InsideExecution = false;
  if (m_SubcaptureRange.CommandListSubcapture() && !m_SubcaptureRange.InRange() && m_InRange) {
    m_InRange = false;
    DumpAnalysisFile();
  }
}

void AnalyzerService::CommandQueueWait(CommandKey callKey,
                                       ObjectKey commandQueueKey,
                                       ObjectKey fenceKey,
                                       UINT64 fenceValue) {
  if (m_BeforeRange) {
    m_GpuExecutionTracker.CommandQueueWait(callKey, commandQueueKey, fenceKey, fenceValue);
  }
}

void AnalyzerService::CommandQueueSignal(CommandKey callKey,
                                         ObjectKey commandQueueKey,
                                         ObjectKey fenceKey,
                                         UINT64 fenceValue) {
  if (m_BeforeRange) {
    m_GpuExecutionTracker.CommandQueueSignal(callKey, commandQueueKey, fenceKey, fenceValue);
  }
}

void AnalyzerService::FenceSignal(CommandKey callKey, ObjectKey fenceKey, UINT64 fenceValue) {
  if (m_BeforeRange) {
    m_GpuExecutionTracker.FenceSignal(callKey, fenceKey, fenceValue);
  }
}

void AnalyzerService::DirectStorageQueueWait(CommandKey callKey,
                                             ObjectKey queueKey,
                                             ObjectKey fenceKey,
                                             UINT64 fenceValue) {
  if (m_BeforeRange) {
    m_GpuExecutionTracker.DirectStorageQueueWait(callKey, queueKey, fenceKey, fenceValue);
  }
}

void AnalyzerService::DirectStorageQueueSignal(CommandKey callKey,
                                               ObjectKey queueKey,
                                               ObjectKey fenceKey,
                                               UINT64 fenceValue) {
  if (m_BeforeRange) {
    m_GpuExecutionTracker.DirectStorageQueueSignal(callKey, queueKey, fenceKey, fenceValue);
  }
}

void AnalyzerService::DirectStorageQueueSubmit(ObjectKey queueKey) {
  if (m_BeforeRange) {
    m_GpuExecutionTracker.DirectStorageQueueSubmit(queueKey);
  }
}

void AnalyzerService::MappedDataMeta(ObjectKey resourceKey) {
  if (m_InRange) {
    m_ObjectsForRestore.insert(resourceKey);
  }
}

void AnalyzerService::CreateXessContext(xessD3D12CreateContextCommand& c) {
  m_ObjectsForRestore.insert(c.m_phContext.Key);
}

void AnalyzerService::CreateXellContext(xellD3D12CreateContextCommand& c) {
  m_ObjectsForRestore.insert(c.m_out_context.Key);
}

void AnalyzerService::CreateXefgContext(xefgSwapChainD3D12CreateContextCommand& c) {
  m_ObjectsForRestore.insert(c.m_phSwapChain.Key);
}

void AnalyzerService::ForceApplicationSwapChainRestore(ObjectKey key) {
  m_ObjectsForRestore.insert(key);
}

void AnalyzerService::CreateDeviceExtensionContext(
    INTC_D3D12_CreateDeviceExtensionContextCommand& c) {
  m_ObjectsForRestore.insert(c.m_ppExtensionContext.Key);
}

void AnalyzerService::CreateDeviceExtensionContext(
    INTC_D3D12_CreateDeviceExtensionContext1Command& c) {
  m_ObjectsForRestore.insert(c.m_ppExtensionContext.Key);
}

void AnalyzerService::CreateDeviceExtensionContext(
    INTC_D3D12_CreateDeviceExtensionContext2Command& c) {
  m_ObjectsForRestore.insert(c.m_ppExtensionContext.Key);
}

void AnalyzerService::AddParent(ObjectKey key, ObjectKey parentKey) {
  if (key && parentKey) {
    m_ParentKeys[key].push_back(parentKey);
  }
}

void AnalyzerService::AddLegacyPreviewInterface(ObjectKey interfaceKey, ObjectKey objectKey) {
  m_LegacyPreviewObjects[interfaceKey] = objectKey;
}

ObjectKey AnalyzerService::GetLegacyPreviewObject(ObjectKey interfaceKey) {
  auto it = m_LegacyPreviewObjects.find(interfaceKey);
  return it != m_LegacyPreviewObjects.end() ? it->second : interfaceKey;
}

void AnalyzerService::ClearReadyExecutables() {
  std::vector<GpuExecutionTracker::Executable*>& executables =
      m_GpuExecutionTracker.GetReadyExecutables();
  for (GpuExecutionTracker::Executable* executable : executables) {
    delete executable;
  }
  executables.clear();
}

void AnalyzerService::DumpAnalysisFile() {
  std::ofstream out(AnalyzerResults::GetAnalysisFileName());

  std::set<ObjectKey> objectKeys;

  out << "COMMAND_LIST_KEYS\n";
  for (ObjectKey key : m_CommandListsForRestore) {
    out << key << "\n";
    if (m_Optimize) {
      objectKeys.insert(key);
    }
  }

  out << "COMMAND_QUEUE_COMMANDS\n";
  for (auto& it : m_CommandQueueCommandsForRestore) {
    out << it.first << "\n";
    if (m_Optimize) {
      for (ObjectKey key : it.second) {
        objectKeys.insert(key);
      }
    }
  }

  m_RaytracingService.Flush();
  m_ExecuteIndirectService.Flush();

  // optimize raytracing
  std::unordered_set<AnalyzerRaytracingService::KeyOffset, KeyOffsetHash> blases;
  for (CommandKey buildKey : m_CommandListService.GetTlases()) {
    for (auto& as : m_RaytracingService.GetBlases(buildKey)) {
      blases.insert(as);
    }
  }
  for (auto& as : m_RaytracingService.GetSources()) {
    blases.insert(as);
  }
  m_RaytracingOptimizationService.Optimize(blases);

  // add pre build info for optimized builds
  for (CommandKey buildKey : m_CommandListService.GetTlases()) {
    m_CommandListService.AddPrebuildInfoForRestore(buildKey);
  }
  for (auto& [buildKey, source] : m_RaytracingOptimizationService.GetOptimizedCommands()) {
    m_CommandListService.AddPrebuildInfoForRestore(buildKey);
    if (source) {
      m_CommandListService.AddPrebuildInfoForRestore(source);
    }
  }

  out << "OBJECTS\n";
  for (ObjectKey key : m_ObjectsForRestore) {
    objectKeys.insert(key);
    FindParents(key, objectKeys);
  }
  for (ObjectKey key : m_CommandListService.GetObjectsForRestore()) {
    objectKeys.insert(key);
    FindParents(key, objectKeys);
  }
  for (ObjectKey key : m_RaytracingService.GetBindingTablesResources()) {
    objectKeys.insert(key);
    FindParents(key, objectKeys);
  }
  for (ObjectKey key : m_ExecuteIndirectService.GetArgumentBuffersResources()) {
    objectKeys.insert(key);
    FindParents(key, objectKeys);
  }
  for (ObjectKey key : m_RaytracingOptimizationService.GetExistingBuffers()) {
    objectKeys.insert(key);
    FindParents(key, objectKeys);
  }
  for (ObjectKey key : objectKeys) {
    if (key) {
      out << key << "\n";
    }
  }

  out << "DESCRIPTORS\n";
  std::set<std::pair<ObjectKey, unsigned>> descriptors;
  for (auto& [heapKey, index] : m_CommandListService.GetDescriptors()) {
    descriptors.insert({heapKey, index});
  }
  for (auto& [heapKey, index] : m_RaytracingService.GetBindingTablesDescriptors()) {
    descriptors.insert({heapKey, index});
  }
  for (auto& [heapKey, index] : descriptors) {
    out << heapKey << " " << index << "\n";
  }

  out << "TLASES\n";
  for (CommandKey buildKey : m_CommandListService.GetTlases()) {
    out << buildKey << "\n";
  }

  out << "BLASES\n";
  for (auto& [buildKey, source] : m_RaytracingOptimizationService.GetOptimizedCommands()) {
    out << buildKey << " " << source << "\n";
  }

  out << "PREBUILD_INFOS\n";
  for (CommandKey prebuildKey : m_CommandListService.GetPrebuildInfosForRestore()) {
    out << prebuildKey << "\n";
  }

  if (!m_RaytracingOptimizationService.GetSerializedCommands().empty()) {
    out << "SERIALIZED_ACCELERATION_STRUCTURES\n";
    for (CommandKey buildKey : m_RaytracingOptimizationService.GetSerializedCommands()) {
      out << buildKey << "\n";
    }
  }
}

void AnalyzerService::FindParents(ObjectKey key, std::set<ObjectKey>& objectKeys) {
  auto it = m_ParentKeys.find(key);
  if (it != m_ParentKeys.end()) {
    for (ObjectKey parentKey : it->second) {
      if (objectKeys.insert(parentKey).second) {
        FindParents(parentKey, objectKeys);
      }
    }
  }
}

} // namespace DirectX
} // namespace gits
