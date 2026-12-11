// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "blockingCallService.h"

#include "clDispatchAuto.h"
#include "log.h"
#include "replayArguments.h"

#include <algorithm>
#include <chrono>
#include <exception>
#include <iterator>
#include <thread>
#include <utility>

namespace gits::opencl {

namespace {

// Flushes the queue of the command that signals `event`: a driver need not start a command that
// was enqueued without blocking before then.
void FlushQueueOf(cl_event event) {
  cl_command_queue queue = nullptr;
  if (g_DispatchTable.clGetEventInfo.load(std::memory_order_acquire)(
          event, CL_EVENT_COMMAND_QUEUE, sizeof(queue), &queue, nullptr) == CL_SUCCESS &&
      queue != nullptr) {
    g_DispatchTable.clFlush.load(std::memory_order_acquire)(queue);
  }
}

// Whether the command that signals `event` completed, or ended with an error, within
// EVENT_STATUS_TIMEOUT. Its queue is flushed first (FlushQueueOf). A status the driver does not
// report does not show that the command ended.
bool CompletesInTime(cl_event event) {
  const auto getEventInfo = g_DispatchTable.clGetEventInfo.load(std::memory_order_acquire);
  FlushQueueOf(event);
  const auto deadline = std::chrono::steady_clock::now() + EVENT_STATUS_TIMEOUT;
  for (;;) {
    cl_int status = CL_QUEUED;
    const cl_int result =
        getEventInfo(event, CL_EVENT_COMMAND_EXECUTION_STATUS, sizeof(status), &status, nullptr);
    if (result != CL_SUCCESS) {
      return false;
    }
    if (status <= CL_COMPLETE) {
      return true;
    }
    if (std::chrono::steady_clock::now() >= deadline) {
      return false;
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(1));
  }
}

} // namespace

void BlockingCallService::Called(const char* name,
                                 uint32_t threadId,
                                 uint64_t key,
                                 cl_event event,
                                 bool ownEvent,
                                 Finish finish,
                                 cl_int* returned) {
  // A blocking call flushes its queue. A call of another queue that waits for the command may
  // return first, where the replay waits for that queue only.
  if (event != nullptr) {
    FlushQueueOf(event);
  }
  m_ByThread[threadId].push_back(Pending{name, key, event, ownEvent, std::move(finish), returned});
}

void BlockingCallService::Returned(uint32_t threadId, uint64_t key) {
  const auto it = m_ByThread.find(threadId);
  if (it == m_ByThread.end()) {
    return;
  }
  std::vector<Pending>& calls = it->second;
  const auto call = std::find_if(calls.rbegin(), calls.rend(),
                                 [key](const Pending& pending) { return pending.Key == key; });
  if (call == calls.rend()) {
    return;
  }
  Pending pending = std::move(*call);
  calls.erase(std::next(call).base());
  if (calls.empty()) {
    m_ByThread.erase(it);
  }
  Complete(pending);
}

void BlockingCallService::Defer(Call call, Launch launch) {
  LaunchDeferred(std::nullopt);
  m_Deferred = Deferred{call, std::move(launch)};
}

void BlockingCallService::LaunchDeferred(std::optional<Call> returned) {
  if (!m_Deferred || m_Launching) {
    return;
  }
  Deferred deferred = std::move(*m_Deferred);
  m_Deferred.reset();
  struct EndOfLaunch {
    BlockingCallService& Service;
    ~EndOfLaunch() {
      Service.m_Launching = false;
      Service.m_LaunchingBlocking = false;
    }
  } endOfLaunch{*this};
  m_Launching = true;
  m_LaunchingBlocking =
      returned && returned->ThreadId == deferred.Of.ThreadId && returned->Key == deferred.Of.Key;
  deferred.OnLaunch();
}

std::vector<BlockingCallService::Call> BlockingCallService::PendingCalls() const {
  std::vector<Call> calls;
  if (m_Deferred) {
    calls.push_back(m_Deferred->Of);
  }
  for (const auto& [threadId, pending] : m_ByThread) {
    for (auto call = pending.rbegin(); call != pending.rend(); ++call) {
      calls.push_back({threadId, call->Key});
    }
  }
  return calls;
}

void BlockingCallService::FinishAll() {
  try {
    LaunchDeferred(std::nullopt);
  } catch (const std::exception& error) {
    LOG_ERROR << "The blocking call the stream ends with could not be replayed: " << error.what();
  }
  std::vector<Pending> calls;
  for (auto& [threadId, pending] : m_ByThread) {
    std::move(pending.begin(), pending.end(), std::back_inserter(calls));
  }
  m_ByThread.clear();
  std::sort(calls.begin(), calls.end(),
            [](const Pending& a, const Pending& b) { return a.Key > b.Key; });
  for (Pending& call : calls) {
    if (call.Event != nullptr && !CompletesInTime(call.Event)) {
      LOG_ERROR << call.Name << ": the stream ends within the blocking call " << call.Key
                << ", whose command did not complete within " << EVENT_STATUS_TIMEOUT.count()
                << " seconds in the replay, or whose status the driver does not report. The "
                   "layers do not get the command.";
      m_Abandoned.push_back(std::move(call));
      continue;
    }
    Complete(call);
  }
}

void BlockingCallService::Complete(Pending& pending) {
  bool completed = false;
  if (pending.Event != nullptr) {
    const cl_int result =
        g_DispatchTable.clWaitForEvents.load(std::memory_order_acquire)(1, &pending.Event);
    completed = result == CL_SUCCESS;
    if (!completed) {
      // A wait may fail while the command still runs and uses the memory the call holds.
      cl_int status = CL_QUEUED;
      const bool ended = g_DispatchTable.clGetEventInfo.load(std::memory_order_acquire)(
                             pending.Event, CL_EVENT_COMMAND_EXECUTION_STATUS, sizeof(status),
                             &status, nullptr) == CL_SUCCESS &&
                         status <= CL_COMPLETE;
      LOG_ERROR << pending.Name << ": the command " << pending.Key
                << ", which the application called blocking, did not complete in the replay: "
                   "clWaitForEvents returned "
                << result << "."
                << (ended ? "" : " It may still run; the layers do not get the command.");
      if (!ended) {
        m_Abandoned.push_back(std::move(pending));
        return;
      }
      completed = status == CL_COMPLETE;
      if (!completed && pending.Returned != nullptr && *pending.Returned == CL_SUCCESS) {
        *pending.Returned = result;
      }
    }
  }
  pending.OnFinish(completed);
  if (pending.OwnEvent && pending.Event != nullptr) {
    g_DispatchTable.clReleaseEvent.load(std::memory_order_acquire)(pending.Event);
  }
}

} // namespace gits::opencl
