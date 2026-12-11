// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "blockingCallService.h"
#include "clDispatchAuto.h"
#include "realFunctions.h"

#include <cstdint>
#include <iostream>
#include <optional>
#include <stdexcept>
#include <string>
#include <vector>

// Tests when the BlockingCallService launches the blocking calls whose launch the runners
// deferred, and whether blocking, without an OpenCL driver: the calls enqueue nothing, so the
// service has no event to wait for.

namespace gits::opencl {

void* dispatch::GetRealFunction(const char*) {
  return nullptr;
}

namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

// Runs commands as the runners of the player do and notes what the service makes of them.
class Replay {
public:
  BlockingCallService Service;
  std::vector<std::string> Log;

  // The runner of the call `key` that the thread `threadId` made blocking.
  void Call(uint32_t threadId, uint64_t key) {
    Service.LaunchDeferred(std::nullopt);
    Service.Defer({threadId, key}, [this, threadId, key] {
      Log.push_back("launch " + std::to_string(key) +
                    (Service.LaunchingBlocking() ? " blocking" : " without blocking"));
      Service.Called("call", threadId, key, nullptr, false,
                     [this, key](bool) { Log.push_back("finish " + std::to_string(key)); });
    });
  }

  // The runner of a command that is not the end of a blocking call.
  void Other(const std::string& name) {
    Service.LaunchDeferred(std::nullopt);
    Log.push_back(name);
  }

  // The runner of the BlockingCallReturnedCommand of the call `key` of the thread `threadId`.
  void Return(uint32_t threadId, uint64_t key) {
    Service.LaunchDeferred(BlockingCallService::Call{threadId, key});
    Service.Returned(threadId, key);
    Log.push_back("returned " + std::to_string(key));
  }
};

void TestCallFollowedByItsReturnBlocks() {
  Replay replay;
  replay.Call(1, 10);
  Check("a deferred call is not launched before the next command",
        replay.Log.empty() && !replay.Service.Launching());
  replay.Return(1, 10);
  Check("a call followed by its return is launched blocking at the return",
        replay.Log == std::vector<std::string>{"launch 10 blocking", "finish 10", "returned 10"});
  Check("no launch is under way after it",
        !replay.Service.Launching() && !replay.Service.LaunchingBlocking());
}

void TestCommandOfAnotherThreadBetween() {
  Replay replay;
  replay.Call(1, 10);
  replay.Other("command of thread 2");
  replay.Return(1, 10);
  Check("a call followed by a command of another thread is launched without blocking before "
        "that command",
        replay.Log == std::vector<std::string>{"launch 10 without blocking", "command of thread 2",
                                               "finish 10", "returned 10"});
}

void TestPendingCalls() {
  Replay replay;
  replay.Call(1, 10);
  replay.Other("command of thread 2");
  replay.Call(1, 11);
  replay.Other("command of thread 1");
  replay.Call(2, 12);
  const std::vector<BlockingCallService::Call> calls = replay.Service.PendingCalls();
  Check("the pending calls are the deferred one, then those of each thread, the last first",
        calls.size() == 3 && calls[0].ThreadId == 2 && calls[0].Key == 12 &&
            calls[1].ThreadId == 1 && calls[1].Key == 11 && calls[2].Key == 10);
  replay.Return(1, 11);
  const std::vector<BlockingCallService::Call> left = replay.Service.PendingCalls();
  Check("a call that returned is not pending",
        left.size() == 2 && left[0].Key + left[1].Key == 10 + 12);
}

void TestReturnOfAnotherCall() {
  Replay replay;
  replay.Call(2, 5);
  replay.Other("command of thread 3");
  replay.Call(1, 10);
  replay.Return(2, 5);
  replay.Return(1, 10);
  Check("a call followed by the return of another call is launched without blocking",
        replay.Log == std::vector<std::string>{"launch 5 without blocking", "command of thread 3",
                                               "launch 10 without blocking", "finish 5",
                                               "returned 5", "finish 10", "returned 10"});

  Replay sameThread;
  sameThread.Call(1, 10);
  sameThread.Return(1, 9);
  sameThread.Return(1, 10);
  Check("a call followed by the return of another key of its thread is launched without "
        "blocking",
        sameThread.Log == std::vector<std::string>{"launch 10 without blocking", "returned 9",
                                                   "finish 10", "returned 10"});

  Replay otherThread;
  otherThread.Call(1, 10);
  otherThread.Return(2, 10);
  otherThread.Return(1, 10);
  Check("a call followed by the return of its key on another thread is launched without "
        "blocking",
        otherThread.Log == std::vector<std::string>{"launch 10 without blocking", "returned 10",
                                                    "finish 10", "returned 10"});
}

void TestCallAfterCall() {
  Replay replay;
  replay.Call(1, 10);
  replay.Call(2, 11);
  replay.Return(2, 11);
  replay.Return(1, 10);
  Check("a call followed by a call of another thread is launched without blocking before it",
        replay.Log == std::vector<std::string>{"launch 10 without blocking", "launch 11 blocking",
                                               "finish 11", "returned 11", "finish 10",
                                               "returned 10"});

  Replay deferTwice;
  deferTwice.Service.Defer({1, 10}, [&deferTwice] { deferTwice.Log.push_back("first"); });
  deferTwice.Service.Defer({2, 11}, [&deferTwice] { deferTwice.Log.push_back("second"); });
  Check("a call deferred while another one is launches the other first",
        deferTwice.Log == std::vector<std::string>{"first"});
}

void TestStreamEndsWithinCall() {
  Replay replay;
  replay.Call(1, 10);
  replay.Service.FinishAll();
  Check("a call the stream ends with is launched without blocking and finished",
        replay.Log == std::vector<std::string>{"launch 10 without blocking", "finish 10"});
  replay.Return(1, 10);
  Check("nothing is launched after the end", replay.Log.size() == 3);
}

void TestLaunchWithinLaunch() {
  BlockingCallService service;
  std::vector<std::string> log;
  service.Defer({1, 10}, [&] {
    Check("a launch is under way while the call runs", service.Launching());
    service.Defer({1, 11}, [&] { log.push_back("launch 11"); });
    service.LaunchDeferred(BlockingCallService::Call{1, 11});
    Check("a launch within a launch does nothing", log.empty());
    Check("whether the call blocks stays as the launch decided", service.LaunchingBlocking());
    log.push_back("launch 10");
  });
  service.LaunchDeferred(BlockingCallService::Call{1, 10});
  Check("the call deferred within a launch waits for the next command",
        log == std::vector<std::string>{"launch 10"});
  service.LaunchDeferred(std::nullopt);
  Check("and is launched then", log == std::vector<std::string>{"launch 10", "launch 11"});
}

void TestFailedLaunch() {
  BlockingCallService service;
  service.Defer({1, 10}, [] { throw std::runtime_error("damaged"); });
  bool thrown = false;
  try {
    service.LaunchDeferred(BlockingCallService::Call{1, 10});
  } catch (const std::runtime_error&) {
    thrown = true;
  }
  Check("the error of a launch reaches the runner of the next command", thrown);
  Check("no launch is under way after an error",
        !service.Launching() && !service.LaunchingBlocking());
  bool launched = false;
  service.Defer({1, 11}, [&] { launched = true; });
  service.LaunchDeferred(BlockingCallService::Call{1, 11});
  Check("a call deferred after an error is launched", launched);

  service.Defer({1, 12}, [] { throw std::runtime_error("damaged"); });
  thrown = false;
  try {
    service.FinishAll();
  } catch (...) {
    thrown = true;
  }
  Check("the error of a launch at the end of the stream is logged", !thrown);
}

unsigned g_Waits = 0;

cl_int CL_API_CALL FailingGetEventInfo(cl_event, cl_event_info, size_t, void*, size_t*) {
  return CL_INVALID_EVENT;
}

cl_int CL_API_CALL CountingWaitForEvents(cl_uint, const cl_event*) {
  ++g_Waits;
  return CL_SUCCESS;
}

// A status the driver does not report does not show that the command of a call the stream ends
// within ended, such as one that waits for a user event no command sets: the service leaves
// the call and its memory to the command, without waiting for it.
void TestStreamEndsWithinCallOfUnknownStatus() {
  const auto getEventInfo = g_DispatchTable.clGetEventInfo.exchange(&FailingGetEventInfo);
  const auto waitForEvents = g_DispatchTable.clWaitForEvents.exchange(&CountingWaitForEvents);
  BlockingCallService service;
  bool finished = false;
  service.Called("call", 1, 10, reinterpret_cast<cl_event>(uintptr_t{0x10}), false,
                 [&finished](bool) { finished = true; });
  service.FinishAll();
  Check("a call whose status the driver does not report is neither waited for nor finished",
        g_Waits == 0 && !finished);
  g_DispatchTable.clGetEventInfo.store(getEventInfo);
  g_DispatchTable.clWaitForEvents.store(waitForEvents);
}

cl_int CL_API_CALL
FailedCommandGetEventInfo(cl_event, cl_event_info name, size_t size, void* value, size_t* sizeRet) {
  if (name != CL_EVENT_COMMAND_EXECUTION_STATUS) {
    return CL_INVALID_VALUE;
  }
  if (value != nullptr && size >= sizeof(cl_int)) {
    *static_cast<cl_int*>(value) = CL_OUT_OF_RESOURCES;
  }
  if (sizeRet != nullptr) {
    *sizeRet = sizeof(cl_int);
  }
  return CL_SUCCESS;
}

cl_int CL_API_CALL FailingWaitForEvents(cl_uint, const cl_event*) {
  return CL_EXEC_STATUS_ERROR_FOR_EVENTS_IN_WAIT_LIST;
}

// The command of a call that the driver enqueued ends with an error: the layers get the error of
// the wait as what the call returned, unless the call failed already.
void TestCommandThatEndsWithError() {
  const auto getEventInfo = g_DispatchTable.clGetEventInfo.exchange(&FailedCommandGetEventInfo);
  const auto waitForEvents = g_DispatchTable.clWaitForEvents.exchange(&FailingWaitForEvents);
  BlockingCallService service;
  const auto event = reinterpret_cast<cl_event>(uintptr_t{0x10});
  cl_int returned = CL_SUCCESS;
  std::optional<bool> completed;
  service.Called(
      "call", 1, 10, event, false, [&](bool done) { completed = done; }, &returned);
  service.Returned(1, 10);
  Check("a call whose command ended with an error returns the error of the wait",
        completed == false && returned == CL_EXEC_STATUS_ERROR_FOR_EVENTS_IN_WAIT_LIST);
  cl_int failed = CL_OUT_OF_HOST_MEMORY;
  service.Called(
      "call", 1, 11, event, false, [](bool) {}, &failed);
  service.Returned(1, 11);
  Check("a call that failed already keeps its error", failed == CL_OUT_OF_HOST_MEMORY);
  g_DispatchTable.clGetEventInfo.store(getEventInfo);
  g_DispatchTable.clWaitForEvents.store(waitForEvents);
}

} // namespace

} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  TestCallFollowedByItsReturnBlocks();
  TestCommandOfAnotherThreadBetween();
  TestPendingCalls();
  TestReturnOfAnotherCall();
  TestCallAfterCall();
  TestStreamEndsWithinCall();
  TestLaunchWithinLaunch();
  TestFailedLaunch();
  TestStreamEndsWithinCallOfUnknownStatus();
  TestCommandThatEndsWithError();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All blocking call service tests passed" << std::endl;
  return 0;
}
