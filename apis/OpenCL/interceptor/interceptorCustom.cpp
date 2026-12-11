// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Hand-written trampolines for clGetExtensionFunctionAddress and
// clGetExtensionFunctionAddressForPlatform. The real OpenCL library exports the core API
// and a few Khronos extensions; applications obtain every other function through these
// two commands. Unlike the generated trampolines, they cannot return the real result
// unchanged: every call the application then made through the returned pointer would
// bypass this interceptor. They are excluded from the generated interceptorAuto.cpp - see
// CUSTOM_TRAMPOLINE_COMMANDS in codegen/generator_interceptor.py.
//
// The application gets the interceptor's own trampoline for a function the real library
// returned, and null otherwise. It never gets the real function itself.

#include "clDispatchAuto.h"
#include "clTypes.h"
#include "driverRouting.h"
#include "interceptorExports.h"
#include "log.h"
#include "logging.h"

#include <mutex>
#include <string>
#include <unordered_set>
#include <vector>

namespace gits::opencl {

namespace {

// Logs `message` followed by `name`, once per distinct text.
void WarnOnce(const char* message, const char* name) {
  static std::mutex warningMutex;
  static std::unordered_set<std::string> alreadyWarned;
  std::string text = std::string(message) + name;
  const std::lock_guard lock(warningMutex);
  if (alreadyWarned.insert(text).second) {
    LOG_WARNING << text;
  }
}

// The interceptor's trampoline of the command `name`.
void* Trampoline(const char* name) noexcept {
  void* trampoline = GetInterceptorProcAddress(name);
  if (trampoline == nullptr) {
    FatalError("interceptor trampoline lookup", name);
  }
  return trampoline;
}

// The platforms of the real OpenCL library.
std::vector<cl_platform_id> GetRealPlatforms() {
  const auto getPlatformIDs = g_DispatchTable.clGetPlatformIDs.load(std::memory_order_acquire);
  cl_uint count = 0;
  if (getPlatformIDs(0, nullptr, &count) != CL_SUCCESS || count == 0) {
    return {};
  }
  std::vector<cl_platform_id> platforms(count);
  if (getPlatformIDs(count, platforms.data(), &count) != CL_SUCCESS) {
    return {};
  }
  platforms.resize(count);
  return platforms;
}

// Asks every platform of the real library for its function `name` and binds each one
// returned to the driver of its platform. Returns the number of functions bound.
size_t BindFunctionOfEveryPlatform(const CommandBinding& binding, const char* name) {
  const auto getFunctionForPlatform =
      g_DispatchTable.clGetExtensionFunctionAddressForPlatform.load(std::memory_order_acquire);
  size_t bound = 0;
  for (const cl_platform_id platform : GetRealPlatforms()) {
    void* function = getFunctionForPlatform(platform, name);
    if (function != nullptr) {
      binding.BindDriverFunction(GetDriverId(platform), function);
      ++bound;
    }
  }
  return bound;
}

// The pointer to hand the application for the function `name`, which the real library
// returned as the valid `realFunction` when asked for `platform`, or for no platform in
// particular if `platform` is null.
void* InterceptedFunction(const char* name, void* realFunction, cl_platform_id platform) noexcept {
  const CommandBinding* binding = FindCommandBinding(name);
  if (binding == nullptr) {
    // Calls through the real function would go unseen.
    WarnOnce("The OpenCL library provides a function that GITS does not intercept. It is "
             "reported to the application as unavailable: ",
             name);
    return nullptr;
  }

  if (!binding->IsRoutedByDriver()) {
    if (!binding->BindLibraryFunction(realFunction)) {
      WarnOnce("The OpenCL library returned a function other than the one already in use, "
               "for a command that takes no object to tell the two apart by. It is "
               "reported to the application as unavailable: ",
               name);
      return nullptr;
    }
    return Trampoline(name);
  }

  if (platform != nullptr) {
    binding->BindDriverFunction(GetDriverId(platform), realFunction);
    return Trampoline(name);
  }

  // Without a platform there is no telling which driver `realFunction` belongs to, and
  // the trampoline has to reach the function of whichever driver owns the objects it is
  // called with. Ask every platform for its own function instead.
  if (BindFunctionOfEveryPlatform(*binding, name) == 0) {
    WarnOnce("The OpenCL library returned a function when asked for no platform in "
             "particular, but no platform returns it when asked directly, so the driver "
             "it belongs to is unknown. It is reported to the application as unavailable: ",
             name);
    return nullptr;
  }
  return Trampoline(name);
}

} // namespace

} // namespace gits::opencl

CL_INTERCEPTOR_EXPORT void* CL_API_CALL clGetExtensionFunctionAddress(const char* func_name) {
  gits::opencl::LogCommandName("clGetExtensionFunctionAddress");
  void* realFunction = gits::opencl::g_DispatchTable.clGetExtensionFunctionAddress.load(
      std::memory_order_acquire)(func_name);
  if (realFunction == nullptr || func_name == nullptr) {
    // The real library does not have this function; report that faithfully.
    return nullptr;
  }
  return gits::opencl::InterceptedFunction(func_name, realFunction, nullptr);
}

CL_INTERCEPTOR_EXPORT void* CL_API_CALL
clGetExtensionFunctionAddressForPlatform(cl_platform_id platform, const char* func_name) {
  gits::opencl::LogCommandName("clGetExtensionFunctionAddressForPlatform");
  void* realFunction = gits::opencl::g_DispatchTable.clGetExtensionFunctionAddressForPlatform.load(
      std::memory_order_acquire)(platform, func_name);
  if (realFunction == nullptr || func_name == nullptr) {
    // The real library does not have this function; report that faithfully.
    return nullptr;
  }
  return gits::opencl::InterceptedFunction(func_name, realFunction, platform);
}
