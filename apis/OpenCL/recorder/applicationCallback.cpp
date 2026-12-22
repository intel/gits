// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "applicationCallback.h"

#include "clDispatchAuto.h"

#include <mutex>
#include <unordered_map>

namespace gits::opencl {

namespace {

struct TracingCallbacks {
  std::mutex Mutex;
  std::unordered_map<cl_tracing_handle, std::unique_ptr<ApplicationCallbackData>> Data;
};

// Never destroyed: the driver may call callbacks on other threads when the process exits.
TracingCallbacks& GetTracingCallbacks() {
  static TracingCallbacks* callbacks = new TracingCallbacks();
  return *callbacks;
}

} // namespace

void KeepUntilContextDestroyed(std::unique_ptr<ApplicationCallbackData> data, cl_context context) {
  if (data == nullptr || context == nullptr) {
    return;
  }
  const auto setDestructorCallback =
      g_DispatchTable.clSetContextDestructorCallback.load(std::memory_order_acquire);
  // A driver without destructor callbacks of contexts, which OpenCL 3.0 added, may call the
  // callback for as long as the process runs.
  setDestructorCallback(
      context,
      [](cl_context, void* userData) { delete static_cast<ApplicationCallbackData*>(userData); },
      data.get());
  static_cast<void>(data.release());
}

void KeepUntilTracingHandleDestroyed(std::unique_ptr<ApplicationCallbackData> data,
                                     cl_tracing_handle handle) {
  if (data == nullptr || handle == nullptr) {
    return;
  }
  TracingCallbacks& callbacks = GetTracingCallbacks();
  const std::lock_guard lock(callbacks.Mutex);
  callbacks.Data[handle] = std::move(data);
}

std::unique_ptr<ApplicationCallbackData> TakeTracingCallbackData(cl_tracing_handle handle) {
  TracingCallbacks& callbacks = GetTracingCallbacks();
  const std::lock_guard lock(callbacks.Mutex);
  auto node = callbacks.Data.extract(handle);
  return node.empty() ? nullptr : std::move(node.mapped());
}

} // namespace gits::opencl
