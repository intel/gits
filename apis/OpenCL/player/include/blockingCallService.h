// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"

#include <cstdint>
#include <functional>
#include <optional>
#include <unordered_map>
#include <vector>

namespace gits::opencl {

// The commands of the stream the application called blocking, from their enqueue to the
// BlockingCallReturnedCommand of the call (see commandsCustom.h). The stream may hold commands
// of other threads between the two that the command waits for, so the runner gives the command
// to the driver without blocking and leaves it here; for clFinish, it enqueues a marker
// instead, which completes after the commands the queue got before the call. At the
// BlockingCallReturnedCommand the service waits for the command, or the marker, to complete
// and finishes the call: the runner's Finish gives the command to the Post of the layers. A
// runner, and the command it holds, is destroyed once the stream reader ran it, so Finish
// holds the command, and the memory of the host the driver reads or fills, until then.
//
// A thread waits in its blocking call. A driver may run a callback of the application in the
// thread meanwhile, whose commands are in the stream before the marker; a blocking call among
// them returns first.
//
// Most blocking calls are followed in the stream by their BlockingCallReturnedCommand, with no
// command between, and a driver may copy a small blocking transfer on the CPU at a fraction of
// the cost of one enqueued without blocking. The runner of a read, write, copy or map called
// blocking therefore leaves its command to the service (Defer), which launches it before the
// next OpenCL command of the stream runs (LaunchDeferred): blocking if that command is the
// BlockingCallReturnedCommand of the call, as nothing else runs while the call waits then, and
// without blocking otherwise. Either way the command goes through Called and Returned. The
// commands of other APIs, which share no objects with those of OpenCL, may run before it.
//
// The runners run on one thread.
class BlockingCallService {
public:
  // Finishes a call; `completed` tells whether the command it enqueued completed in the replay.
  using Finish = std::function<void(bool completed)>;
  // Runs the runner of a call whose launch was deferred.
  using Launch = std::function<void()>;

  // The call `Key` that the thread `ThreadId` made blocking.
  struct Call {
    uint32_t ThreadId{};
    uint64_t Key{};
  };

  BlockingCallService() = default;
  BlockingCallService(const BlockingCallService&) = delete;
  BlockingCallService& operator=(const BlockingCallService&) = delete;

  // The command `key` of `name`, which the thread `threadId` called blocking, was given to the
  // driver, which signals `event` when the command completed; null if the replay enqueued
  // nothing. The service releases `event` after it finished the call if `ownEvent`, an event
  // the runner asked the driver for. If the command ends with an error, the service sets
  // `returned`, the error code of the call, to the error of the wait before it finishes the
  // call, unless the call failed already.
  void Called(const char* name,
              uint32_t threadId,
              uint64_t key,
              cl_event event,
              bool ownEvent,
              Finish finish,
              cl_int* returned = nullptr);

  // The call `key` of the thread `threadId` returned: waits for its command and finishes it.
  void Returned(uint32_t threadId, uint64_t key);

  // Keeps `launch`, which gives the command of the blocking call `call` to the driver, until the
  // next command of the stream runs. A call deferred before is launched first.
  void Defer(Call call, Launch launch);

  // A command of the stream is about to run, the BlockingCallReturnedCommand of `returned` if
  // given: launches the deferred call, if any, blocking if `returned` is that call.
  void LaunchDeferred(std::optional<Call> returned);

  // Whether a deferred call is being launched; its runner neither defers it again nor launches
  // another.
  bool Launching() const {
    return m_Launching;
  }

  // Whether the call being launched is given to the driver blocking.
  bool LaunchingBlocking() const {
    return m_LaunchingBlocking;
  }

  // The calls that did not return yet: the deferred one first, then those of each thread, the
  // one made last first.
  std::vector<Call> PendingCalls() const;

  // The stream ended: launches the deferred call without blocking, then finishes the pending
  // calls whose command the driver reports ended within EVENT_STATUS_TIMEOUT. The stream of an
  // application that ended within a blocking call has one. The driver may still use the memory
  // of the others, which is kept until the player exits.
  void FinishAll();

private:
  struct Pending {
    const char* Name{};
    uint64_t Key{};
    cl_event Event{};
    bool OwnEvent{};
    Finish OnFinish;
    cl_int* Returned{};
  };

  // Waits for the command of `pending` and finishes it. A command of which the replay does not
  // know whether it ended, because the wait failed, is abandoned instead.
  void Complete(Pending& pending);

  // The calls of each thread, the one made last at the back.
  std::unordered_map<uint32_t, std::vector<Pending>> m_ByThread;
  // The calls whose command may still run, with the memory it uses, kept until the player exits.
  std::vector<Pending> m_Abandoned;

  struct Deferred {
    Call Of;
    Launch OnLaunch;
  };
  std::optional<Deferred> m_Deferred;
  bool m_Launching{};
  bool m_LaunchingBlocking{};
};

} // namespace gits::opencl
