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
  decltype(&::clGetCommandQueueInfo) clGetCommandQueueInfo{};
  decltype(&::clEnqueueMarkerWithWaitList) clEnqueueMarkerWithWaitList{};
  decltype(&::clEnqueueBarrierWithWaitList) clEnqueueBarrierWithWaitList{};
  decltype(&::clGetEventInfo) clGetEventInfo{};
  decltype(&::clRetainEvent) clRetainEvent{};
  decltype(&::clReleaseEvent) clReleaseEvent{};
  decltype(&::clFlush) clFlush{};
};

} // namespace gits::opencl
