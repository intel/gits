// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"

namespace gits::opencl {

// The functions of the OpenCL driver that the recorder or the player gives a plugin, because a
// plugin is a library of its own and has no dispatch table. Each one goes to the driver that
// owns the object it is called with and bypasses the wrappers of the recorder, so a call does
// not reach the layers or the stream. A plugin may call them from the layers it implements.
struct PluginDriverFunctions {
  decltype(&::clGetMemObjectInfo) clGetMemObjectInfo{};
  decltype(&::clRetainMemObject) clRetainMemObject{};
  decltype(&::clReleaseMemObject) clReleaseMemObject{};
  decltype(&::clGetImageInfo) clGetImageInfo{};
  decltype(&::clGetKernelInfo) clGetKernelInfo{};
  decltype(&::clEnqueueReadBuffer) clEnqueueReadBuffer{};
  decltype(&::clEnqueueReadImage) clEnqueueReadImage{};
  decltype(&::clEnqueueReadBufferRect) clEnqueueReadBufferRect{};
  decltype(&::clGetCommandQueueInfo) clGetCommandQueueInfo{};
  decltype(&::clRetainCommandQueue) clRetainCommandQueue{};
  decltype(&::clReleaseCommandQueue) clReleaseCommandQueue{};
  decltype(&::clEnqueueMarkerWithWaitList) clEnqueueMarkerWithWaitList{};
  decltype(&::clEnqueueBarrierWithWaitList) clEnqueueBarrierWithWaitList{};
  decltype(&::clGetEventInfo) clGetEventInfo{};
  decltype(&::clGetEventProfilingInfo) clGetEventProfilingInfo{};
  decltype(&::clRetainEvent) clRetainEvent{};
  decltype(&::clReleaseEvent) clReleaseEvent{};
  decltype(&::clFlush) clFlush{};
  decltype(&::clEnqueueSVMMemcpy) clEnqueueSVMMemcpy{};
  clGetMemAllocInfoINTEL_fn clGetMemAllocInfoINTEL{};
  clEnqueueMemcpyINTEL_fn clEnqueueMemcpyINTEL{};
  // Not of the driver, and only from the player: gives each 8-byte word of the `size` bytes at
  // `data`, aligned as one at `source`, that is an address in shared virtual or unified shared
  // memory of the replay the address of the stream (see SvmService::RecordedAddresses), unless
  // OpenCL.Player.TranslateStoredSvmAddresses is off. Returns how many words changed. Adds to
  // `ambiguous` the words that are the start of one allocation and the end of another, which
  // give different addresses of the stream: what they are in the stream is not known.
  size_t (*StreamAddresses)(uint8_t* data, size_t size, const void* source, size_t* ambiguous){};
  // New members go at the end, so that those before keep their places.
  // Waits for events that clGetEventInfo reported CL_COMPLETE, so that the host sees what their
  // commands wrote; no other events are waited for with it. In the recorder, in a callback of the
  // application, where OpenCL leaves a wait undefined, it returns CL_SUCCESS at once and
  // synchronizes nothing (see InApplicationCallback).
  decltype(&::clWaitForEvents) clWaitForEvents{};
  // Not of the driver, and only from the recorder: whether the calling thread runs a callback of
  // the application.
  bool (*InApplicationCallback)(){};
};

} // namespace gits::opencl
