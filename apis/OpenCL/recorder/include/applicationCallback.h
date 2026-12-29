// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"
#include "usmMemoryService.h"

#include <memory>
#include <tuple>

// The callbacks of the application that commands give the driver. While a stream is recorded or
// a layer waits for commands (FollowsApplicationCallbacks), the driver gets a callback of the
// recorder in place of each, which calls the application's in a UsmMemoryService::CallbackScope,
// where the recorder reads no shared memory through a device and passes no wait of a plugin to
// the driver.
// The recorder's callback finds the application's callback and user data through its own user
// data, which is freed once the driver calls the callback no more (APPLICATION_CALLBACKS in
// codegen/generator_recorder.py). The command records the application's callback.

namespace gits::opencl {

struct ApplicationCallbackData {
  void (*Function)(){}; // The application's callback, cast to its own type to be called.
  void* UserData{};
};

// Frees `data` once the driver destroyed `context`, or at once without a context.
void KeepUntilContextDestroyed(std::unique_ptr<ApplicationCallbackData> data, cl_context context);
// Frees `data` once the application destroyed `handle` (TakeTracingCallbackData), or at once
// without a handle.
void KeepUntilTracingHandleDestroyed(std::unique_ptr<ApplicationCallbackData> data,
                                     cl_tracing_handle handle);
// The data kept for `handle`, or null, taken before the driver destroys it and kept again if it
// did not: once it did, it may give the address to a handle another thread creates.
std::unique_ptr<ApplicationCallbackData> TakeTracingCallbackData(cl_tracing_handle handle);

enum class CallbackCalls {
  Once,
  Repeatedly
};

// The callback the driver gets for `function`, the application's, which the driver calls with
// `userData`, during the call that gives it or later: the recorder's if it `follows` the
// callback. After the call, the wrapper tells how long the driver calls it.
template <typename Function>
class ApplicationCallback {
public:
  ApplicationCallback(Function function, void* userData, CallbackCalls calls, bool follows)
      : m_Callback(function), m_UserData(userData) {
    if (function == nullptr || !follows) {
      return;
    }
    m_Data = std::make_unique<ApplicationCallbackData>(
        ApplicationCallbackData{reinterpret_cast<void (*)()>(function), userData});
    m_Callback = calls == CallbackCalls::Once ? Call<true> : Call<false>;
    m_UserData = m_Data.get();
  }
  ApplicationCallback(const ApplicationCallback&) = delete;
  ApplicationCallback& operator=(const ApplicationCallback&) = delete;

  Function Callback() const {
    return m_Callback;
  }
  void* UserData() const {
    return m_UserData;
  }

  // The driver calls the callback once if `taken`, which it may have done already, and never
  // otherwise.
  void Taken(bool taken) {
    if (taken) {
      static_cast<void>(m_Data.release());
    }
  }
  // The driver calls the callback until it destroyed `context`.
  void KeptWithContext(cl_context context) {
    KeepUntilContextDestroyed(std::move(m_Data), context);
  }
  // The driver calls the callback until the application destroyed `handle`.
  void KeptWithTracingHandle(cl_tracing_handle handle) {
    KeepUntilTracingHandleDestroyed(std::move(m_Data), handle);
  }

private:
  // The user data is the last argument of every callback.
  template <bool Once>
  static constexpr Function Call = [](auto... arguments) {
    std::tuple<decltype(arguments)...> values(arguments...);
    void*& userData = std::get<sizeof...(arguments) - 1>(values);
    auto* const data = static_cast<ApplicationCallbackData*>(userData);
    const std::unique_ptr<ApplicationCallbackData> owned(Once ? data : nullptr);
    userData = data->UserData;
    const UsmMemoryService::CallbackScope scope;
    std::apply(reinterpret_cast<Function>(data->Function), values);
  };

  Function m_Callback{};
  void* m_UserData{};
  std::unique_ptr<ApplicationCallbackData> m_Data;
};

} // namespace gits::opencl
