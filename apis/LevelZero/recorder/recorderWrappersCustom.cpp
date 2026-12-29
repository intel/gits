// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Hand-written wrappers of zeDriverGetExtensionFunctionAddress and
// zesDriverGetExtensionFunctionAddress, through which applications obtain the functions of
// extensions from a driver. Unlike the generated wrappers, they do not return the real
// result unchanged: every call the application then made through the returned pointer would
// bypass the recorder. They are excluded from the generated recorderWrappersAuto.cpp - see
// CUSTOM_WRAPPER_COMMANDS in codegen/generator_recorder.py.
//
// For a function the driver returned, the application gets the recorder's wrapper if the
// recorder has one and the real loader exports the command, which the wrapper calls: the
// loader sends the call to the driver owning the handles passed in. Any other function is
// given to the application as the driver returned it, with a warning that GITS will not
// observe calls to it: reporting it as unavailable would change what the application does.

#include "recorderWrappers.h"

#include "log.h"
#include "realFunctions.h"
#include "zeDispatchAuto.h"
#include "zeTypes.h"

#include <cstring>
#include <mutex>
#include <string>
#include <unordered_set>

namespace gits::levelzero {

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

// The pointer to hand the application for the function `name`, which the driver returned
// as `driverFunction`.
void* FunctionForApplication(const char* name, void* driverFunction) {
  void* wrapper = GetGeneratedRecorderWrapper(name);
  if (wrapper == nullptr) {
    WarnOnce("The Level Zero driver provides a function that GITS has no wrapper for. It "
             "is passed to the application unmodified, and GITS will not observe calls to "
             "it: ",
             name);
    return driverFunction;
  }
  if (dispatch::GetRealFunction(name) == nullptr) {
    WarnOnce("The Level Zero driver provides a function that the real Level Zero loader "
             "does not export. It is passed to the application unmodified, and GITS will "
             "not observe calls to it: ",
             name);
    return driverFunction;
  }
  return wrapper;
}

// The body of the wrappers of `command`, one of the two commands that return extension
// functions. `getDriverFunction` asks the driver for the function `name`, storing it in
// `*ppFunctionAddress`.
template <typename GetDriverFunction>
ze_result_t LookUpExtensionFunction(const char* command,
                                    const char* name,
                                    void** ppFunctionAddress,
                                    GetDriverFunction getDriverFunction) {
  LogCommandName(command);
  const ze_result_t result = getDriverFunction();
  if (result == ZE_RESULT_SUCCESS && name != nullptr && ppFunctionAddress != nullptr &&
      *ppFunctionAddress != nullptr) {
    *ppFunctionAddress = FunctionForApplication(name, *ppFunctionAddress);
  }
  return result;
}

ze_result_t ZE_APICALL Wrapper_zeDriverGetExtensionFunctionAddress(
    ze_driver_handle_t hDriver, const char* name, void** ppFunctionAddress) noexcept {
  static constexpr char command[] = "zeDriverGetExtensionFunctionAddress";
  return InvokeRecorderOrDie(command, [&] {
    return LookUpExtensionFunction(command, name, ppFunctionAddress, [&] {
      return g_DispatchTable.zeDriverGetExtensionFunctionAddress.load(std::memory_order_acquire)(
          hDriver, name, ppFunctionAddress);
    });
  });
}

ze_result_t ZE_APICALL Wrapper_zesDriverGetExtensionFunctionAddress(
    zes_driver_handle_t hDriver, const char* name, void** ppFunctionAddress) noexcept {
  static constexpr char command[] = "zesDriverGetExtensionFunctionAddress";
  return InvokeRecorderOrDie(command, [&] {
    return LookUpExtensionFunction(command, name, ppFunctionAddress, [&] {
      return g_DispatchTable.zesDriverGetExtensionFunctionAddress.load(std::memory_order_acquire)(
          hDriver, name, ppFunctionAddress);
    });
  });
}

} // namespace

void* GetCustomRecorderWrapper(const char* name) {
  if (std::strcmp(name, "zeDriverGetExtensionFunctionAddress") == 0) {
    return CheckedWrapper<decltype(&::zeDriverGetExtensionFunctionAddress)>(
        &Wrapper_zeDriverGetExtensionFunctionAddress);
  }
  if (std::strcmp(name, "zesDriverGetExtensionFunctionAddress") == 0) {
    return CheckedWrapper<decltype(&::zesDriverGetExtensionFunctionAddress)>(
        &Wrapper_zesDriverGetExtensionFunctionAddress);
  }
  return nullptr;
}

} // namespace gits::levelzero
