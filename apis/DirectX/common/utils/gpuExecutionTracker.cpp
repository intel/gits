// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "gpuExecutionTracker.h"
#include "arguments.h"
#include "log.h"

#include <queue>

namespace gits {
namespace DirectX {

void GpuExecutionTracker::CommandQueueWait(CommandKey callKey,
                                           ObjectKey commandQueueKey,
                                           ObjectKey fenceKey,
                                           UINT64 fenceValue) {
  auto it = m_SignaledFences.find(fenceKey);
  if (it != m_SignaledFences.end() && it->second >= fenceValue) {
    return;
  }

  WaitEvent* waitEvent = new WaitEvent();
  waitEvent->CallKey = callKey;
  waitEvent->CommandQueueKey = commandQueueKey;
  waitEvent->Fence.Key = fenceKey;
  waitEvent->Fence.Value = fenceValue;
  m_QueueEvents[commandQueueKey].push_back(waitEvent);
}

void GpuExecutionTracker::CommandQueueSignal(CommandKey callKey,
                                             ObjectKey commandQueueKey,
                                             ObjectKey fenceKey,
                                             UINT64 fenceValue) {
  auto it = m_QueueEvents.find(commandQueueKey);
  if (it == m_QueueEvents.end() || it->second.empty()) {
    FenceSignal(callKey, fenceKey, fenceValue);
  } else {
    SignalEvent* signalEvent = new SignalEvent();
    signalEvent->CallKey = callKey;
    signalEvent->CommandQueueKey = commandQueueKey;
    signalEvent->Fence.Key = fenceKey;
    signalEvent->Fence.Value = fenceValue;
    it->second.push_back(signalEvent);
  }
}

void GpuExecutionTracker::FenceSignal(CommandKey callKey, ObjectKey fenceKey, UINT64 fenceValue) {
  std::queue<SignalEvent*> signaled;
  auto* initialSignal = new SignalEvent{};
  initialSignal->CallKey = callKey;
  initialSignal->Fence = {fenceKey, fenceValue};
  signaled.push(initialSignal);

  while (!signaled.empty()) {
    SignalEvent* signalEvent = signaled.front();
    m_SignaledFences[signalEvent->Fence.Key] = signalEvent->Fence.Value;

    for (auto& it : m_QueueEvents) {
      while (!it.second.empty()) {
        QueueEvent* queueEvent = it.second.front();
        if (queueEvent->Kind == QueueEventKind::Wait) {
          WaitEvent* waitEvent = static_cast<WaitEvent*>(queueEvent);
          auto itFence = m_SignaledFences.find(waitEvent->Fence.Key);
          if (itFence != m_SignaledFences.end() && itFence->second >= waitEvent->Fence.Value) {
            delete queueEvent;
          } else {
            break;
          }
        } else if (queueEvent->Kind == QueueEventKind::Execute) {
          m_ReadyExecutables.push_back(static_cast<Executable*>(queueEvent));
        } else if (queueEvent->Kind == QueueEventKind::Signal) {
          signaled.push(static_cast<SignalEvent*>(queueEvent));
        }
        it.second.pop_front();
      }
    }

    delete signalEvent;
    signaled.pop();
  }
}

bool GpuExecutionTracker::IsCommandQueueWaiting(ObjectKey commandQueueKey) {
  auto it = m_QueueEvents.find(commandQueueKey);
  if (it == m_QueueEvents.end() || it->second.empty()) {
    return false;
  }
  return true;
}

void GpuExecutionTracker::Execute(CommandKey callKey,
                                  ObjectKey commandQueueKey,
                                  Executable* executable) {
  executable->CallKey = callKey;
  executable->CommandQueueKey = commandQueueKey;
  auto it = m_QueueEvents.find(commandQueueKey);
  if (it == m_QueueEvents.end() || it->second.empty()) {
    m_ReadyExecutables.push_back(executable);
  } else {
    it->second.push_back(executable);
  }
}

std::optional<UINT64> GpuExecutionTracker::GetFenceValue(ObjectKey fenceKey) const {
  auto it = m_SignaledFences.find(fenceKey);
  if (it == m_SignaledFences.end()) {
    return std::nullopt;
  }
  return it->second;
}

void GpuExecutionTracker::DirectStorageQueueWait(CommandKey callKey,
                                                 ObjectKey queueKey,
                                                 ObjectKey fenceKey,
                                                 UINT64 fenceValue) {
  if (!fenceKey) {
    return;
  }
  WaitEvent* waitEvent = new WaitEvent();
  waitEvent->CallKey = callKey;
  waitEvent->CommandQueueKey = queueKey;
  waitEvent->Fence.Key = fenceKey;
  waitEvent->Fence.Value = fenceValue;
  m_UnsubmittedDirectStorageEvents[queueKey].push_back(waitEvent);
}

void GpuExecutionTracker::DirectStorageQueueSignal(CommandKey callKey,
                                                   ObjectKey queueKey,
                                                   ObjectKey fenceKey,
                                                   UINT64 fenceValue) {
  SignalEvent* signalEvent = new SignalEvent();
  signalEvent->CallKey = callKey;
  signalEvent->CommandQueueKey = queueKey;
  signalEvent->Fence.Key = fenceKey;
  signalEvent->Fence.Value = fenceValue;
  m_UnsubmittedDirectStorageEvents[queueKey].push_back(signalEvent);
}

void GpuExecutionTracker::DirectStorageQueueExecute(CommandKey callKey,
                                                    ObjectKey queueKey,
                                                    Executable* executable) {
  executable->CallKey = callKey;
  executable->CommandQueueKey = queueKey;
  m_UnsubmittedDirectStorageEvents[queueKey].push_back(executable);
}

void GpuExecutionTracker::DirectStorageQueueSubmit(ObjectKey queueKey) {
  auto it = m_UnsubmittedDirectStorageEvents.find(queueKey);
  if (it == m_UnsubmittedDirectStorageEvents.end()) {
    return;
  }
  std::vector<QueueEvent*> events = std::move(it->second);
  m_UnsubmittedDirectStorageEvents.erase(it);

  for (QueueEvent* event : events) {
    switch (event->Kind) {
    case QueueEventKind::Wait: {
      auto* waitEvent = static_cast<WaitEvent*>(event);
      CommandQueueWait(waitEvent->CallKey, queueKey, waitEvent->Fence.Key, waitEvent->Fence.Value);
      delete waitEvent;
    } break;
    case QueueEventKind::Signal: {
      auto* signalEvent = static_cast<SignalEvent*>(event);
      CommandQueueSignal(signalEvent->CallKey, queueKey, signalEvent->Fence.Key,
                         signalEvent->Fence.Value);
      delete signalEvent;
    } break;
    case QueueEventKind::Execute:
      Execute(event->CallKey, queueKey, static_cast<Executable*>(event));
      break;
    }
  }
}

} // namespace DirectX
} // namespace gits
