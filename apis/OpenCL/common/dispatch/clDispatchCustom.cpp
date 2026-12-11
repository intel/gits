// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Routes written by hand for the commands whose driver the generated routes cannot find
// from the arguments of a call. clDispatchAuto.h declares them and the generated routes
// call them; DISPATCH_CUSTOM_COMMANDS in codegen/command_routing.py lists the commands.
//
// All of them belong to the tracing interface of Intel's driver. Its commands take a
// tracing handle, which is not an OpenCL object: it does not start with an ICD dispatch
// pointer, so nothing in the handle tells which driver created it. The device the handle
// was created for does, and is remembered here from the call creating a handle until the
// call destroying it.

#include "clDispatchAuto.h"

#include "log.h"

#include <mutex>
#include <shared_mutex>
#include <string>
#include <unordered_map>
#include <unordered_set>

namespace gits::opencl {

namespace {

// What the driver reports for a null device and for a tracing handle it cannot use.
constexpr OpenCLError INVALID_VALUE{CL_INVALID_VALUE, "CL_INVALID_VALUE"};

// The devices that tracing handles were created for.
class TracingHandles {
public:
  void Add(cl_tracing_handle handle, cl_device_id device) noexcept {
    const std::unique_lock lock(m_Mutex);
    m_Devices[handle] = device;
  }

  // The device `handle` was created for, or null for a handle that is not known.
  cl_device_id Find(cl_tracing_handle handle) const noexcept {
    const std::shared_lock lock(m_Mutex);
    const auto it = m_Devices.find(handle);
    return it == m_Devices.end() ? nullptr : it->second;
  }

  // Forgets `handle`. Returns the device it was created for, or null for a handle that
  // is not known.
  cl_device_id Remove(cl_tracing_handle handle) noexcept {
    const std::unique_lock lock(m_Mutex);
    const auto it = m_Devices.find(handle);
    if (it == m_Devices.end()) {
      return nullptr;
    }
    const cl_device_id device = it->second;
    m_Devices.erase(it);
    return device;
  }

  // Records a call of `command` that is not sent to a driver because of its handle, which
  // is null if `isNull` is set and not known otherwise. Returns whether it is the first
  // such call of the command.
  bool NoteRejectedCall(const char* command, bool isNull) noexcept {
    const std::unique_lock lock(m_Mutex);
    return (isNull ? m_CommandsCalledWithNullHandle : m_CommandsCalledWithUnknownHandle)
        .insert(command)
        .second;
  }

private:
  mutable std::shared_mutex m_Mutex;
  std::unordered_map<cl_tracing_handle, cl_device_id> m_Devices;
  std::unordered_set<std::string> m_CommandsCalledWithNullHandle;
  std::unordered_set<std::string> m_CommandsCalledWithUnknownHandle;
};

TracingHandles& GetTracingHandles() noexcept {
  static TracingHandles tracingHandles;
  return tracingHandles;
}

// Finds, among `functions`, the function of the command `command` to call for the
// tracing handle `handle`, which was created for `device`; `device` is null for a handle
// that is not known. The lookup fails, with a log line the first time, for a null handle
// and for a handle that is not known: neither selects a driver. Both are reported as
// CL_INVALID_VALUE, which is what the driver reports for a handle it cannot use.
DriverFunctionLookup FindTracingFunction(const char* command,
                                         DriverFunctions& functions,
                                         cl_tracing_handle handle,
                                         cl_device_id device) noexcept {
  if (device != nullptr) {
    return FindDriverFunction(command, functions, device, INVALID_VALUE);
  }
  if (GetTracingHandles().NoteRejectedCall(command, handle == nullptr)) {
    if (handle == nullptr) {
      LOG_WARNING << "OpenCL function " << command
                  << " was called with a null tracing handle, which selects no driver to "
                     "send the call to. Such calls fail with CL_INVALID_VALUE.";
    } else {
      LOG_WARNING << "OpenCL function " << command
                  << " was called with a tracing handle that clCreateTracingHandleINTEL did "
                     "not return, or that clDestroyTracingHandleINTEL has destroyed. Such a "
                     "handle selects no driver to send the call to. Such calls fail with "
                     "CL_INVALID_VALUE.";
    }
  }
  return {nullptr, INVALID_VALUE.Code};
}

// Sends a call of `command`, whose first parameter is the tracing handle `handle`, to
// the driver of the handle.
template <typename Function, typename... Arguments>
cl_int CallForTracingHandle(const char* command,
                            DriverFunctions& functions,
                            cl_tracing_handle handle,
                            Arguments... arguments) {
  const DriverFunctionLookup driverLookup =
      FindTracingFunction(command, functions, handle, GetTracingHandles().Find(handle));
  if (driverLookup.Function == nullptr) {
    return driverLookup.Error;
  }
  return reinterpret_cast<Function>(driverLookup.Function)(handle, arguments...);
}

} // namespace

cl_int CustomRoute_clCreateTracingHandleINTEL(DriverFunctions& functions,
                                              cl_device_id device,
                                              void (*callback)(ClFunctionId fid,
                                                               cl_callback_data* callbackData,
                                                               void* userData),
                                              void* userData,
                                              cl_tracing_handle* handle) {
  // A null device is reported as the driver reports it.
  const DriverFunctionLookup driverLookup =
      FindDriverFunction("clCreateTracingHandleINTEL", functions, device, INVALID_VALUE);
  if (driverLookup.Function == nullptr) {
    return driverLookup.Error;
  }
  const cl_int result = reinterpret_cast<OpenCLDispatchTable::clCreateTracingHandleINTELPtr>(
      driverLookup.Function)(device, callback, userData, handle);
  if (result == CL_SUCCESS && handle != nullptr && *handle != nullptr) {
    GetTracingHandles().Add(*handle, device);
  }
  return result;
}

cl_int CustomRoute_clSetTracingPointINTEL(DriverFunctions& functions,
                                          cl_tracing_handle handle,
                                          ClFunctionId fid,
                                          cl_bool enable) {
  return CallForTracingHandle<OpenCLDispatchTable::clSetTracingPointINTELPtr>(
      "clSetTracingPointINTEL", functions, handle, fid, enable);
}

cl_int CustomRoute_clDestroyTracingHandleINTEL(DriverFunctions& functions,
                                               cl_tracing_handle handle) {
  // The handle is forgotten before the call, not after it: once the driver has destroyed
  // the handle, a handle another thread creates may get the same address, and forgetting
  // that address afterwards would forget the new handle.
  const cl_device_id device = GetTracingHandles().Remove(handle);
  const DriverFunctionLookup driverLookup =
      FindTracingFunction("clDestroyTracingHandleINTEL", functions, handle, device);
  cl_int result = driverLookup.Error;
  if (driverLookup.Function != nullptr) {
    result = reinterpret_cast<OpenCLDispatchTable::clDestroyTracingHandleINTELPtr>(
        driverLookup.Function)(handle);
  }
  if (result != CL_SUCCESS && device != nullptr) {
    // The handle still exists.
    GetTracingHandles().Add(handle, device);
  }
  return result;
}

cl_int CustomRoute_clEnableTracingINTEL(DriverFunctions& functions, cl_tracing_handle handle) {
  return CallForTracingHandle<OpenCLDispatchTable::clEnableTracingINTELPtr>("clEnableTracingINTEL",
                                                                            functions, handle);
}

cl_int CustomRoute_clDisableTracingINTEL(DriverFunctions& functions, cl_tracing_handle handle) {
  return CallForTracingHandle<OpenCLDispatchTable::clDisableTracingINTELPtr>(
      "clDisableTracingINTEL", functions, handle);
}

cl_int CustomRoute_clGetTracingStateINTEL(DriverFunctions& functions,
                                          cl_tracing_handle handle,
                                          cl_bool* enable) {
  return CallForTracingHandle<OpenCLDispatchTable::clGetTracingStateINTELPtr>(
      "clGetTracingStateINTEL", functions, handle, enable);
}

} // namespace gits::opencl
