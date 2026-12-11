// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Hand-written wrappers of clGetExtensionFunctionAddress and
// clGetExtensionFunctionAddressForPlatform. The real OpenCL library exports the core API
// and a few Khronos extensions; applications obtain every other function through these
// two commands. Unlike the generated wrappers, they do not return the real result
// unchanged: every call the application then made through the returned pointer would
// bypass the recorder. They are excluded from the generated recorderWrappersAuto.cpp -
// see CUSTOM_WRAPPER_COMMANDS in codegen/generator_recorder.py.
//
// For a function the real library returned, the application gets the recorder's wrapper
// if the recorder has one. A function without a wrapper - one that no registry
// describes, or a command the generators leave out - is given to the application as
// the real library returned it, with a warning that GITS will not observe calls to it:
// reporting it as unavailable would change what the application does.

#include "recorderWrappers.h"

#include "clDispatchAuto.h"
#include "clTypes.h"
#include "driverRouting.h"
#include "log.h"

#include <cstring>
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

// The wrapper of the intercepted command `name`, which the recorder has.
void* GetRecorderWrapper(const char* name) {
  void* wrapper = FindRecorderWrapper(name);
  if (wrapper == nullptr) {
    FatalWrapperError("recorder wrapper lookup", name);
  }
  return wrapper;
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
void* FunctionForApplication(const char* name, void* realFunction, cl_platform_id platform) {
  const CommandBinding* binding = FindCommandBinding(name);
  if (binding == nullptr) {
    // Asked for no platform in particular, the real library chose the driver whose
    // function this is; the application gets that same function.
    WarnOnce("The OpenCL library provides a function that GITS has no wrapper for. It is "
             "passed to the application unmodified, and GITS will not observe calls to "
             "it: ",
             name);
    return realFunction;
  }

  if (!binding->IsRoutedByDriver()) {
    if (!binding->BindLibraryFunction(realFunction)) {
      WarnOnce("The OpenCL library returned a function other than the one already in use, "
               "for a command that takes no object to tell the two apart by. It is "
               "reported to the application as unavailable: ",
               name);
      return nullptr;
    }
    return GetRecorderWrapper(name);
  }

  if (platform != nullptr) {
    binding->BindDriverFunction(GetDriverId(platform), realFunction);
    return GetRecorderWrapper(name);
  }

  // Without a platform there is no telling which driver `realFunction` belongs to, and
  // the wrapper has to reach the function of whichever driver owns the objects it is
  // called with. Ask every platform for its own function instead.
  if (BindFunctionOfEveryPlatform(*binding, name) == 0) {
    WarnOnce("The OpenCL library returned a function when asked for no platform in "
             "particular, but no platform returns it when asked directly, so the driver "
             "it belongs to is unknown. It is reported to the application as unavailable: ",
             name);
    return nullptr;
  }
  return GetRecorderWrapper(name);
}

// The body of the wrappers of `command`, one of the two commands that return extension
// functions. `getRealFunction` asks the real library for the function `name`, for
// `platform` or for no platform in particular if `platform` is null.
template <typename GetRealFunction>
void* LookUpExtensionFunction(const char* command,
                              const char* name,
                              cl_platform_id platform,
                              GetRealFunction getRealFunction) {
  LogCommandName(command);
  void* realFunction = getRealFunction();
  if (realFunction == nullptr || name == nullptr) {
    // The real library does not have this function; report that faithfully.
    return nullptr;
  }
  return FunctionForApplication(name, realFunction, platform);
}

void* CL_API_CALL Wrapper_clGetExtensionFunctionAddress(const char* func_name) noexcept {
  static constexpr char command[] = "clGetExtensionFunctionAddress";
  return CallOrDie(command, [&] {
    return LookUpExtensionFunction(command, func_name, nullptr, [&] {
      return g_DispatchTable.clGetExtensionFunctionAddress.load(std::memory_order_acquire)(
          func_name);
    });
  });
}

void* CL_API_CALL Wrapper_clGetExtensionFunctionAddressForPlatform(cl_platform_id platform,
                                                                   const char* func_name) noexcept {
  static constexpr char command[] = "clGetExtensionFunctionAddressForPlatform";
  return CallOrDie(command, [&] {
    return LookUpExtensionFunction(command, func_name, platform, [&] {
      return g_DispatchTable.clGetExtensionFunctionAddressForPlatform.load(
          std::memory_order_acquire)(platform, func_name);
    });
  });
}

} // namespace

void* GetCustomRecorderWrapper(const char* name) {
  if (std::strcmp(name, "clGetExtensionFunctionAddress") == 0) {
    return CheckedWrapper<decltype(&::clGetExtensionFunctionAddress)>(
        &Wrapper_clGetExtensionFunctionAddress);
  }
  if (std::strcmp(name, "clGetExtensionFunctionAddressForPlatform") == 0) {
    return CheckedWrapper<decltype(&::clGetExtensionFunctionAddressForPlatform)>(
        &Wrapper_clGetExtensionFunctionAddressForPlatform);
  }
  return nullptr;
}

} // namespace gits::opencl
