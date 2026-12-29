// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "blockingCallService.h"

#include "log.h"
#include "zeDispatchAuto.h"

#include <algorithm>
#include <atomic>
#include <condition_variable>
#include <exception>
#include <mutex>
#include <stdexcept>
#include <thread>
#include <utility>

namespace gits::levelzero {

namespace {

// How long the player waits for a call where it returned in the stream before it warns.
constexpr std::chrono::seconds RETURN_WARNING_DELAY{10};

bool CapturesIntoGraph(const void* commandList) {
  const auto result =
      g_DispatchTable.zeCommandListIsGraphCaptureEnabledExt.load(std::memory_order_acquire)(
          static_cast<ze_command_list_handle_t>(const_cast<void*>(commandList)));
  if (result != ZE_RESULT_QUERY_TRUE && result != ZE_RESULT_QUERY_FALSE) {
    throw std::runtime_error("Level Zero: cannot determine whether a command list is capturing "
                             "a graph, which decides whether its calls block.");
  }
  return result == ZE_RESULT_QUERY_TRUE;
}

} // namespace

// A thread that runs the calls it is given, one at a time.
class BlockingCallService::Worker {
public:
  Worker() : m_State(std::make_shared<State>()), m_Thread([state = m_State] { Run(*state); }) {}

  ~Worker() {
    bool running = false;
    {
      const std::lock_guard lock(m_State->Mutex);
      m_State->Stop = true;
      running = m_State->Started != m_State->Ended;
    }
    m_State->Wake.notify_one();
    // A thread still in the driver keeps what its call holds, and the state it shares.
    if (running) {
      m_Thread.detach();
    } else {
      m_Thread.join();
    }
  }

  Worker(const Worker&) = delete;
  Worker& operator=(const Worker&) = delete;

  std::future<void> Start(Call call) {
    std::packaged_task<void()> task(std::move(call));
    std::future<void> done = task.get_future();
    {
      const std::lock_guard lock(m_State->Mutex);
      m_State->Task = std::move(task);
      ++m_State->Started;
    }
    m_State->Wake.notify_one();
    return done;
  }

private:
  struct State {
    std::mutex Mutex;
    std::condition_variable Wake;
    std::packaged_task<void()> Task;
    uint64_t Started{};
    uint64_t Ended{};
    bool Stop{};
  };

  static void Run(State& state) {
    std::unique_lock lock(state.Mutex);
    while (true) {
      state.Wake.wait(lock, [&] { return state.Task.valid() || state.Stop; });
      if (!state.Task.valid()) {
        return;
      }
      std::packaged_task<void()> task = std::move(state.Task);
      lock.unlock();
      task();
      lock.lock();
      ++state.Ended;
    }
  }

  std::shared_ptr<State> m_State;
  std::thread m_Thread;
};

BlockingCallService& BlockingCallService::Get() {
  static BlockingCallService instance;
  return instance;
}

BlockingCallService::BlockingCallService() = default;

BlockingCallService::~BlockingCallService() = default;

void BlockingCallService::QueueCreated(const void* queue, ze_command_queue_mode_t mode) {
  Destroyed(queue);
  if (mode != ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS) {
    m_MayBlock.insert(queue);
  }
}

void BlockingCallService::CommandListCreated(const void* commandList,
                                             ze_command_queue_mode_t mode) {
  Destroyed(commandList);
  if (mode != ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS) {
    m_MayBlock.insert(commandList);
    m_CommandLists.insert(commandList);
  }
}

void BlockingCallService::Destroyed(const void* object) {
  m_MayBlock.erase(object);
  m_CommandLists.erase(object);
}

void BlockingCallService::GraphCaptureStarted() {
  ++m_GraphCaptures;
}

void BlockingCallService::GraphCaptureEnded() {
  if (m_GraphCaptures != 0) {
    --m_GraphCaptures;
  }
}

void BlockingCallService::SetCaptureQuery(CaptureQuery query) {
  m_CaptureQuery = std::move(query);
}

bool BlockingCallService::Blocks(const void* object) const {
  if (!m_MayBlock.contains(object)) {
    return false;
  }
  // A queue never captures; asking the driver about one passes it the wrong kind of handle.
  if (m_GraphCaptures == 0 || !m_CommandLists.contains(object)) {
    return true;
  }
  return !(m_CaptureQuery ? m_CaptureQuery(object) : CapturesIntoGraph(object));
}

void BlockingCallService::Called(
    const char* name, uint32_t threadId, uint64_t key, Call call, Finish finish) {
  std::unique_ptr<Worker> worker;
  if (m_Idle.empty()) {
    worker = std::make_unique<Worker>();
  } else {
    worker = std::move(m_Idle.back());
    m_Idle.pop_back();
  }
  std::future<void> done = worker->Start(std::move(call));
  m_Pending.push_back({name, threadId, key, std::move(done), std::move(worker), std::move(finish)});
}

void BlockingCallService::Returned(uint32_t threadId, uint64_t key) {
  const auto it = std::ranges::find_if(m_Pending, [&](const Pending& pending) {
    return pending.ThreadId == threadId && pending.Key == key;
  });
  if (it == m_Pending.end()) {
    return;
  }
  Pending pending = std::move(*it);
  m_Pending.erase(it);
  if (pending.Done.wait_for(RETURN_WARNING_DELAY) == std::future_status::timeout) {
    LOG_WARNING << pending.Name << ": the player waits for the call " << key
                << ", which returned at this point of the stream when it was recorded, for "
                << "more than " << RETURN_WARNING_DELAY.count() << " seconds.";
  }
  Complete(pending);
}

uint64_t BlockingCallService::FinishAll(std::chrono::milliseconds timeout) {
  std::vector<Pending> calls = std::exchange(m_Pending, {});
  std::ranges::sort(calls, {}, &Pending::Key);
  uint64_t failed = 0;
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  for (Pending& call : calls) {
    if (call.Done.wait_until(deadline) == std::future_status::timeout) {
      ++failed;
      LOG_ERROR << call.Name << ": the stream ends within the call " << call.Key
                << ", which waits for its work on the device, and the call did not return "
                << "within " << std::chrono::duration_cast<std::chrono::seconds>(timeout).count()
                << " seconds of the end. The layers do not get the command.";
      continue;
    }
    // One call that failed does not keep the others from finishing.
    try {
      Complete(call);
    } catch (const std::exception& exception) {
      ++failed;
      LOG_ERROR << call.Name << ": the call " << call.Key << " failed: " << exception.what();
    }
  }
  return failed;
}

bool BlockingCallService::Wait(std::chrono::milliseconds timeout) const {
  const auto deadline = std::chrono::steady_clock::now() + timeout;
  return std::ranges::all_of(m_Pending, [&](const Pending& pending) {
    return pending.Done.wait_until(deadline) == std::future_status::ready;
  });
}

std::vector<std::pair<uint32_t, uint64_t>> BlockingCallService::PendingCalls() const {
  std::vector<std::pair<uint32_t, uint64_t>> calls;
  calls.reserve(m_Pending.size());
  for (const Pending& pending : m_Pending) {
    calls.emplace_back(pending.ThreadId, pending.Key);
  }
  return calls;
}

void BlockingCallService::Complete(Pending& pending) {
  m_Idle.push_back(std::move(pending.Thread));
  pending.Done.get();
  pending.OnFinish();
}

} // namespace gits::levelzero
