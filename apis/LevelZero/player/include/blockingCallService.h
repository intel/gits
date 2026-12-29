// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "replayArgumentResolver.h"
#include "zeTypes.h"

#include <chrono>
#include <cstdint>
#include <functional>
#include <future>
#include <memory>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gits::levelzero {

// A command whose call to the driver runs in a thread of its own, with what its arguments were
// resolved into, which the driver reads and writes until the call returns.
template <typename CommandT>
struct BlockingCall {
  explicit BlockingCall(CommandT&& command) : Command(std::move(command)) {}

  CommandT Command;
  ReplayArgumentResolver Resolver;
};

// Replays potentially blocking submissions in worker threads. In default mode the driver
// decides whether to wait for device completion. The stream thread can then replay commands
// between the call and its return, such as a host signal that unblocks the work.
// The stream marks the return (BlockingCallReturnedCommand), where the player waits for the
// call and the layers get the command.
//
// Only the call to the driver runs in the thread of the call. The player gives the commands to
// the layers and to the services on its own thread, so the service takes no lock. The threads
// are kept for later calls, as starting a thread takes longer than many such calls.
class BlockingCallService {
public:
  using Call = std::function<void()>;
  using Finish = std::function<void()>;

  static constexpr std::chrono::seconds END_OF_STREAM_TIMEOUT{60};

  static BlockingCallService& Get();

  BlockingCallService();
  ~BlockingCallService();
  BlockingCallService(const BlockingCallService&) = delete;
  BlockingCallService& operator=(const BlockingCallService&) = delete;

  // A command queue or an immediate command list of the replay was created.
  void QueueCreated(const void* queue, ze_command_queue_mode_t mode);
  void CommandListCreated(const void* commandList, ze_command_queue_mode_t mode);
  // `object` is a queue or a command list.
  void Destroyed(const void* object);
  // A command list started capturing its commands into a graph, or the capture ended. The
  // appends to a list capture run nothing. A fork, a pause or a resume changes which lists
  // capture without a command that names them, so while a capture exists the service asks the
  // driver.
  void GraphCaptureStarted();
  void GraphCaptureEnded();
  // Whether `commandList` captures into a graph, replaced for tests, by default asked of the
  // driver.
  using CaptureQuery = std::function<bool(const void* commandList)>;
  void SetCaptureQuery(CaptureQuery query);
  // Whether calls that submit work to `object` may block.
  bool Blocks(const void* object) const;

  // Starts `call`, the call to the driver of the command `key` of the recorded thread
  // `threadId`, named `name`, in a thread of its own. `finish` gives the command to the layers
  // when the call returned in the stream (Returned), or when the stream ended (FinishAll).
  void Called(const char* name, uint32_t threadId, uint64_t key, Call call, Finish finish);
  // The call `key` of the recorded thread `threadId` returned in the stream: waits for it and
  // finishes it. Does nothing for a call that was not started, as one that does not block in
  // the replay.
  void Returned(uint32_t threadId, uint64_t key);
  // The stream ended within the calls that were started and did not return in it: waits for
  // each, for up to `timeout` in all, and finishes them in the order of the stream. A call
  // that does not return in time is left to run and the layers do not get its command; nor do
  // they get that of a call that threw, which does not keep the others from finishing. Returns
  // the number of calls that timed out or threw, which the player counts as replay failures.
  [[nodiscard]] uint64_t FinishAll(std::chrono::milliseconds timeout = END_OF_STREAM_TIMEOUT);

  // Waits up to `timeout` in all for the driver to return from the calls that were started and
  // not finished, without finishing them. Returns whether it returned from each.
  [[nodiscard]] bool Wait(std::chrono::milliseconds timeout) const;

  // The recorded thread and the key of each call that was started and not finished.
  std::vector<std::pair<uint32_t, uint64_t>> PendingCalls() const;

private:
  class Worker;

  struct Pending {
    const char* Name{};
    uint32_t ThreadId{};
    uint64_t Key{};
    std::future<void> Done;
    std::unique_ptr<Worker> Thread;
    Finish OnFinish;
  };

  void Complete(Pending& pending);

  std::unordered_set<const void*> m_MayBlock;
  // The immediate command lists among them, the only ones the driver can tell are capturing.
  std::unordered_set<const void*> m_CommandLists;
  size_t m_GraphCaptures{};
  CaptureQuery m_CaptureQuery;
  std::vector<Pending> m_Pending;
  std::vector<std::unique_ptr<Worker>> m_Idle;
};

} // namespace gits::levelzero
