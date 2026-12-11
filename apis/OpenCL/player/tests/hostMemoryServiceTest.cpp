// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "hostMemoryService.h"
#include "clDispatchAuto.h"
#include "realFunctions.h"

#include <cstdint>
#include <iostream>
#include <map>
#include <vector>

// Tests when the HostMemoryService frees the memory of the commands of a queue, with a driver
// whose markers report the status a test gives them.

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

std::map<cl_event, cl_int> g_Status;
std::vector<cl_event> g_ReleasedEvents;

cl_int CL_API_CALL
FakeGetEventInfo(cl_event event, cl_event_info name, size_t size, void* value, size_t* sizeRet) {
  const auto found = g_Status.find(event);
  if (name != CL_EVENT_COMMAND_EXECUTION_STATUS || found == g_Status.end()) {
    return CL_INVALID_VALUE;
  }
  if (value != nullptr && size >= sizeof(cl_int)) {
    *static_cast<cl_int*>(value) = found->second;
  }
  if (sizeRet != nullptr) {
    *sizeRet = sizeof(cl_int);
  }
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeRetainEvent(cl_event) {
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeReleaseEvent(cl_event event) {
  g_ReleasedEvents.push_back(event);
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeQueueReference(cl_command_queue) {
  return CL_SUCCESS;
}

cl_event Event(uintptr_t value) {
  return reinterpret_cast<cl_event>(value);
}

// A marker that failed does not tell that the other commands before it stopped using the memory,
// which one that completed does.
void TestMemoryOfFailedMarkerIsKept() {
  HostMemoryService service;
  const auto queue = reinterpret_cast<cl_command_queue>(uintptr_t{0x100});
  const cl_event failed = Event(0x10);
  const cl_event completed = Event(0x20);
  service.KeepUntilFinished(1, queue, std::vector<uint8_t>(16));
  service.FinishCalled(1, failed);
  service.KeepUntilFinished(1, queue, std::vector<uint8_t>(8));
  service.FinishCalled(1, completed);
  g_Status[failed] = CL_SUBMITTED;
  g_Status[completed] = CL_RUNNING;
  service.Waited();
  Check("the memory of markers that did not end is kept",
        g_ReleasedEvents.empty() && service.BytesKeptUntilExit() == 0);
  g_Status[failed] = CL_OUT_OF_RESOURCES;
  g_Status[completed] = CL_COMPLETE;
  service.Waited();
  Check("the memory of a failed marker is kept until the exit, and that of a completed one freed",
        g_ReleasedEvents == std::vector<cl_event>{failed, completed} &&
            service.BytesKeptUntilExit() == 16);
  service.Waited();
  Check("the markers are not asked again", g_ReleasedEvents.size() == 2);
}

} // namespace

} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  g_DispatchTable.clGetEventInfo.store(&FakeGetEventInfo);
  g_DispatchTable.clRetainEvent.store(&FakeRetainEvent);
  g_DispatchTable.clReleaseEvent.store(&FakeReleaseEvent);
  g_DispatchTable.clRetainCommandQueue.store(&FakeQueueReference);
  g_DispatchTable.clReleaseCommandQueue.store(&FakeQueueReference);
  TestMemoryOfFailedMarkerIsKept();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All host memory service tests passed" << std::endl;
  return 0;
}
