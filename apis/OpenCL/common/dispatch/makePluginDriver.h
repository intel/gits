// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clDispatchAuto.h"
#include "pluginDriver.h"

#include <atomic>

namespace gits::opencl {

// The functions a plugin may call, taken from the dispatch table of this binary. A member of
// the table is always callable: it holds the real function, a route to the driver of the
// object a call is for, or a thunk that resolves either.
inline PluginDriverFunctions MakePluginDriverFunctions() {
  PluginDriverFunctions functions;
  functions.clFinish = g_DispatchTable.clFinish.load(std::memory_order_acquire);
  functions.clGetMemObjectInfo = g_DispatchTable.clGetMemObjectInfo.load(std::memory_order_acquire);
  functions.clGetImageInfo = g_DispatchTable.clGetImageInfo.load(std::memory_order_acquire);
  functions.clGetKernelInfo = g_DispatchTable.clGetKernelInfo.load(std::memory_order_acquire);
  functions.clEnqueueReadBuffer =
      g_DispatchTable.clEnqueueReadBuffer.load(std::memory_order_acquire);
  functions.clEnqueueReadImage = g_DispatchTable.clEnqueueReadImage.load(std::memory_order_acquire);
  return functions;
}

} // namespace gits::opencl
