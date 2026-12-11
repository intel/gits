// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "skippedCommand.h"

#include "clDispatchAuto.h"

#include <stdexcept>

namespace gits::opencl {

cl_int EnqueueSkippedCommand(cl_command_queue queue,
                             cl_uint numEvents,
                             const cl_event* waitList,
                             cl_event* event) {
  const auto enqueueMarker =
      g_DispatchTable.clEnqueueMarkerWithWaitList.load(std::memory_order_acquire);
  if (enqueueMarker == nullptr) {
    throw std::runtime_error(
        "A layer of the player skipped a command, but the OpenCL driver has no "
        "clEnqueueMarkerWithWaitList (OpenCL 1.2) to enqueue in its place.");
  }
  if (numEvents != 0) {
    return enqueueMarker(queue, numEvents, waitList, event);
  }
  cl_context context = nullptr;
  cl_int error = g_DispatchTable.clGetCommandQueueInfo.load(std::memory_order_acquire)(
      queue, CL_QUEUE_CONTEXT, sizeof(context), &context, nullptr);
  if (error != CL_SUCCESS) {
    return error;
  }
  const cl_event done =
      g_DispatchTable.clCreateUserEvent.load(std::memory_order_acquire)(context, &error);
  if (error != CL_SUCCESS) {
    return error;
  }
  error = g_DispatchTable.clSetUserEventStatus.load(std::memory_order_acquire)(done, CL_COMPLETE);
  if (error == CL_SUCCESS) {
    error = enqueueMarker(queue, 1, &done, event);
  }
  g_DispatchTable.clReleaseEvent.load(std::memory_order_acquire)(done);
  return error;
}

} // namespace gits::opencl
