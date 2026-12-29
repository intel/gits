// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clDispatchAuto.h"
#include "extensionFunctions.h"
#include "pluginDriver.h"

#include <atomic>
#include <mutex>

namespace gits::opencl {

// The dispatch table reaches a function of an extension only for the drivers the application
// obtained it from, so a plugin that calls one the application never looked up binds the
// function of every platform first.
inline void BindPluginExtensionFunctions() {
  static std::once_flag bound;
  std::call_once(bound, [] {
    BindExtensionFunction("clGetMemAllocInfoINTEL", nullptr, nullptr);
    BindExtensionFunction("clEnqueueMemcpyINTEL", nullptr, nullptr);
  });
}

inline cl_int CL_API_CALL PluginGetMemAllocInfoINTEL(cl_context context,
                                                     const void* ptr,
                                                     cl_mem_info_intel name,
                                                     size_t size,
                                                     void* value,
                                                     size_t* sizeRet) {
  BindPluginExtensionFunctions();
  return g_DispatchTable.clGetMemAllocInfoINTEL.load(std::memory_order_acquire)(
      context, ptr, name, size, value, sizeRet);
}

inline cl_int CL_API_CALL PluginEnqueueMemcpyINTEL(cl_command_queue queue,
                                                   cl_bool blocking,
                                                   void* destination,
                                                   const void* source,
                                                   size_t size,
                                                   cl_uint waitCount,
                                                   const cl_event* waitList,
                                                   cl_event* event) {
  BindPluginExtensionFunctions();
  return g_DispatchTable.clEnqueueMemcpyINTEL.load(std::memory_order_acquire)(
      queue, blocking, destination, source, size, waitCount, waitList, event);
}

// The functions a plugin may call, taken from the dispatch table of this binary. A member of
// the table is always callable: it holds the real function, a route to the driver of the
// object a call is for, or a thunk that resolves either.
inline PluginDriverFunctions MakePluginDriverFunctions() {
  PluginDriverFunctions functions;
  functions.clGetMemObjectInfo = g_DispatchTable.clGetMemObjectInfo.load(std::memory_order_acquire);
  functions.clRetainMemObject = g_DispatchTable.clRetainMemObject.load(std::memory_order_acquire);
  functions.clReleaseMemObject = g_DispatchTable.clReleaseMemObject.load(std::memory_order_acquire);
  functions.clGetImageInfo = g_DispatchTable.clGetImageInfo.load(std::memory_order_acquire);
  functions.clGetKernelInfo = g_DispatchTable.clGetKernelInfo.load(std::memory_order_acquire);
  functions.clEnqueueReadBuffer =
      g_DispatchTable.clEnqueueReadBuffer.load(std::memory_order_acquire);
  functions.clEnqueueReadImage = g_DispatchTable.clEnqueueReadImage.load(std::memory_order_acquire);
  functions.clEnqueueReadBufferRect =
      g_DispatchTable.clEnqueueReadBufferRect.load(std::memory_order_acquire);
  functions.clGetCommandQueueInfo =
      g_DispatchTable.clGetCommandQueueInfo.load(std::memory_order_acquire);
  functions.clRetainCommandQueue =
      g_DispatchTable.clRetainCommandQueue.load(std::memory_order_acquire);
  functions.clReleaseCommandQueue =
      g_DispatchTable.clReleaseCommandQueue.load(std::memory_order_acquire);
  functions.clEnqueueMarkerWithWaitList =
      g_DispatchTable.clEnqueueMarkerWithWaitList.load(std::memory_order_acquire);
  functions.clEnqueueBarrierWithWaitList =
      g_DispatchTable.clEnqueueBarrierWithWaitList.load(std::memory_order_acquire);
  functions.clGetEventInfo = g_DispatchTable.clGetEventInfo.load(std::memory_order_acquire);
  functions.clGetEventProfilingInfo =
      g_DispatchTable.clGetEventProfilingInfo.load(std::memory_order_acquire);
  functions.clWaitForEvents = g_DispatchTable.clWaitForEvents.load(std::memory_order_acquire);
  functions.clRetainEvent = g_DispatchTable.clRetainEvent.load(std::memory_order_acquire);
  functions.clReleaseEvent = g_DispatchTable.clReleaseEvent.load(std::memory_order_acquire);
  functions.clFlush = g_DispatchTable.clFlush.load(std::memory_order_acquire);
  functions.clEnqueueSVMMemcpy = g_DispatchTable.clEnqueueSVMMemcpy.load(std::memory_order_acquire);
  functions.clGetMemAllocInfoINTEL = &PluginGetMemAllocInfoINTEL;
  functions.clEnqueueMemcpyINTEL = &PluginEnqueueMemcpyINTEL;
  return functions;
}

} // namespace gits::opencl
