// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "skippedCommand.h"

#include "clDispatchAuto.h"

#include <catch2/catch_test_macros.hpp>

#include <stdexcept>
#include <vector>

// Tests what the player enqueues in the place of a skipped command, with fake entries of the
// dispatch table in the place of an OpenCL driver. The handles are made up; nothing reads
// through them.

namespace gits::opencl {

namespace {

const auto QUEUE = reinterpret_cast<cl_command_queue>(0x100);
const auto CONTEXT = reinterpret_cast<cl_context>(0x200);
const auto USER_EVENT = reinterpret_cast<cl_event>(0x300);
const auto MARKER_EVENT = reinterpret_cast<cl_event>(0x400);

struct Calls {
  cl_int CreateUserEventError = CL_SUCCESS;
  cl_context UserEventContext{};
  unsigned UserEventsCreated = 0;
  cl_int UserEventStatus = 1;
  std::vector<cl_event> Released;
  unsigned Markers = 0;
  std::vector<cl_event> MarkerWaitList;
};

Calls g_Calls;

cl_int CL_API_CALL FakeGetCommandQueueInfo(
    cl_command_queue queue, cl_command_queue_info name, size_t size, void* value, size_t*) {
  if (queue != QUEUE || name != CL_QUEUE_CONTEXT || size != sizeof(cl_context)) {
    return CL_INVALID_VALUE;
  }
  *static_cast<cl_context*>(value) = CONTEXT;
  return CL_SUCCESS;
}

cl_event CL_API_CALL FakeCreateUserEvent(cl_context context, cl_int* error) {
  g_Calls.UserEventContext = context;
  *error = g_Calls.CreateUserEventError;
  if (*error != CL_SUCCESS) {
    return nullptr;
  }
  ++g_Calls.UserEventsCreated;
  return USER_EVENT;
}

cl_int CL_API_CALL FakeSetUserEventStatus(cl_event event, cl_int status) {
  if (event == USER_EVENT) {
    g_Calls.UserEventStatus = status;
  }
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeReleaseEvent(cl_event event) {
  g_Calls.Released.push_back(event);
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeEnqueueMarkerWithWaitList(cl_command_queue queue,
                                                 cl_uint numEvents,
                                                 const cl_event* waitList,
                                                 cl_event* event) {
  ++g_Calls.Markers;
  g_Calls.MarkerWaitList.assign(waitList, waitList + numEvents);
  // A user event in the wait list that is not complete would hold the marker back forever.
  for (cl_uint i = 0; i < numEvents; ++i) {
    if (waitList[i] == USER_EVENT && g_Calls.UserEventStatus != CL_COMPLETE) {
      return CL_INVALID_EVENT_WAIT_LIST;
    }
  }
  if (queue != QUEUE) {
    return CL_INVALID_COMMAND_QUEUE;
  }
  if (event != nullptr) {
    *event = MARKER_EVENT;
  }
  return CL_SUCCESS;
}

void TestEmptyWaitList() {
  g_Calls = {};
  cl_event event = nullptr;
  const cl_int result = EnqueueSkippedCommand(QUEUE, 0, nullptr, &event);
  UNSCOPED_INFO("a command without a wait list is replaced with a marker that succeeds");
  CHECK((result == CL_SUCCESS && event == MARKER_EVENT && g_Calls.Markers == 1));
  UNSCOPED_INFO("the marker waits only for a user event of the context of the queue");
  CHECK((g_Calls.UserEventsCreated == 1 && g_Calls.UserEventContext == CONTEXT &&
         g_Calls.MarkerWaitList == std::vector<cl_event>{USER_EVENT}));
  UNSCOPED_INFO("the user event is complete before the marker and released after it");
  CHECK((g_Calls.UserEventStatus == CL_COMPLETE &&
         g_Calls.Released == std::vector<cl_event>{USER_EVENT}));
}

void TestRecordedWaitList() {
  g_Calls = {};
  const cl_event waitList[] = {reinterpret_cast<cl_event>(0x500),
                               reinterpret_cast<cl_event>(0x600)};
  cl_event event = nullptr;
  const cl_int result = EnqueueSkippedCommand(QUEUE, 2, waitList, &event);
  UNSCOPED_INFO("a command with a wait list is replaced with a marker with exactly that list");
  CHECK((result == CL_SUCCESS && event == MARKER_EVENT && g_Calls.Markers == 1 &&
         g_Calls.MarkerWaitList == std::vector<cl_event>(waitList, waitList + 2)));
  UNSCOPED_INFO("no user event is made for a command with a wait list");
  CHECK((g_Calls.UserEventsCreated == 0 && g_Calls.Released.empty()));
}

void TestNoEvent() {
  g_Calls = {};
  UNSCOPED_INFO("a command without an event is replaced with a marker without one");
  CHECK((EnqueueSkippedCommand(QUEUE, 0, nullptr, nullptr) == CL_SUCCESS && g_Calls.Markers == 1));
}

void TestFailures() {
  g_Calls = {};
  g_Calls.CreateUserEventError = CL_OUT_OF_HOST_MEMORY;
  cl_event event = nullptr;
  UNSCOPED_INFO("a user event the driver refuses returns its error, without a marker");
  CHECK((EnqueueSkippedCommand(QUEUE, 0, nullptr, &event) == CL_OUT_OF_HOST_MEMORY &&
         g_Calls.Markers == 0 && event == nullptr && g_Calls.Released.empty()));

  g_Calls = {};
  const auto otherQueue = reinterpret_cast<cl_command_queue>(0x700);
  UNSCOPED_INFO("a queue the driver does not know returns the error of the query");
  CHECK((EnqueueSkippedCommand(otherQueue, 0, nullptr, &event) == CL_INVALID_VALUE &&
         g_Calls.UserEventsCreated == 0 && g_Calls.Markers == 0));
}

void TestNoMarker() {
  const auto enqueueMarker = g_DispatchTable.clEnqueueMarkerWithWaitList.exchange(nullptr);
  UNSCOPED_INFO("a driver without clEnqueueMarkerWithWaitList stops the replay");
  CHECK_THROWS_AS(EnqueueSkippedCommand(QUEUE, 0, nullptr, nullptr), std::runtime_error);
  g_DispatchTable.clEnqueueMarkerWithWaitList.store(enqueueMarker);
}

TEST_CASE("OpenCL skipped command: replacement markers and events", "[OpenCL][skippedCommand]") {
  g_DispatchTable.clGetCommandQueueInfo.store(&FakeGetCommandQueueInfo);
  g_DispatchTable.clCreateUserEvent.store(&FakeCreateUserEvent);
  g_DispatchTable.clSetUserEventStatus.store(&FakeSetUserEventStatus);
  g_DispatchTable.clReleaseEvent.store(&FakeReleaseEvent);
  g_DispatchTable.clEnqueueMarkerWithWaitList.store(&FakeEnqueueMarkerWithWaitList);
  SECTION("empty wait list") {
    TestEmptyWaitList();
  }
  SECTION("recorded wait list") {
    TestRecordedWaitList();
  }
  SECTION("no event") {
    TestNoEvent();
  }
  SECTION("failures") {
    TestFailures();
  }
  SECTION("no marker") {
    TestNoMarker();
  }
}

} // namespace
} // namespace gits::opencl
