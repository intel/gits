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
// loader sends the call to the driver owning the handles passed in. Recording a stream stops
// with an error for any other function, since the calls the application made to it would be
// missing from the stream. Without a recorded stream such a function is given to the
// application as the driver returned it, with a warning that GITS will not observe calls to
// it: reporting it as unavailable would change what the application does.
//
// The command is captured as the generated wrappers capture theirs, with the function the
// driver returned.

#include "recorderWrappers.h"

#include "captureManager.h"
#include "commandsAuto.h"
#include "handleArgumentUpdaters.h"
#include "log.h"
#include "realFunctions.h"
#include "zeDispatchAuto.h"
#include "zeTypes.h"

#include <cstring>
#include <mutex>
#include <stdexcept>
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
// as `driverFunction`. While a stream is recorded, a function the recorder cannot wrap fails
// the recording: the calls the application made through the driver's pointer would be
// missing from the stream.
void* FunctionForApplication(const char* name, void* driverFunction) {
  // A recorder a plugin closed early takes no more calls, so none is missing from its stream.
  const bool recording = RecordingEnabled() && CaptureManager::Get().RecorderAcceptsCommands();
  void* wrapper = GetGeneratedRecorderWrapper(name);
  if (wrapper == nullptr) {
    if (recording) {
      throw std::runtime_error(
          std::string("The Level Zero driver provides a function that GITS has no wrapper "
                      "for, so the stream could not hold the calls the application makes "
                      "to it: ") +
          name);
    }
    WarnOnce("The Level Zero driver provides a function that GITS has no wrapper for. It "
             "is passed to the application unmodified, and GITS will not observe calls to "
             "it: ",
             name);
    return driverFunction;
  }
  if (dispatch::GetRealFunction(name) == nullptr) {
    if (recording) {
      throw std::runtime_error(
          std::string("The Level Zero driver provides a function that the real Level Zero "
                      "loader does not export, so GITS cannot record the calls the "
                      "application makes to it: ") +
          name);
    }
    WarnOnce("The Level Zero driver provides a function that the real Level Zero loader "
             "does not export. It is passed to the application unmodified, and GITS will "
             "not observe calls to it: ",
             name);
    return driverFunction;
  }
  return wrapper;
}

// Calls `getDriverFunction`, which asks the driver for the function `name` and stores it in
// `*ppFunctionAddress`, and captures the call as `CommandT` when CaptureActive().
template <typename CommandT, typename DriverHandleT, typename GetDriverFunction>
ze_result_t CallDriver(DriverHandleT hDriver,
                       const char* name,
                       void** ppFunctionAddress,
                       GetDriverFunction getDriverFunction) {
  if (!CaptureActive()) {
    return getDriverFunction();
  }
  CaptureManager& manager = CaptureManager::Get();
  // Like the generated wrappers, give the layers only the key, thread and result when none
  // of them reads the arguments.
  const bool buildsArguments = manager.BuildsCommandArguments();
  CommandT command =
      buildsArguments ? CommandT(CurrentThreadId(), hDriver, name, ppFunctionAddress) : CommandT();
  command.m_ThreadId = CurrentThreadId();
  command.m_Key = manager.CreateCommandKey();
  if (buildsArguments) {
    UpdateHandle(manager, command.m_hDriver);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  command.m_Return.Value = getDriverFunction();
  if (buildsArguments && command.m_Return.Value == ZE_RESULT_SUCCESS) {
    command.CaptureWritten(ppFunctionAddress);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  return command.m_Return.Value;
}

// The body of the wrappers of the two commands that return extension functions, recorded as
// `CommandT`. `getDriverFunction` asks the driver for the function `name`, storing it in
// `*ppFunctionAddress`.
template <typename CommandT, typename DriverHandleT, typename GetDriverFunction>
ze_result_t LookUpExtensionFunction(DriverHandleT hDriver,
                                    const char* name,
                                    void** ppFunctionAddress,
                                    GetDriverFunction getDriverFunction) {
  const ze_result_t result =
      CallDriver<CommandT>(hDriver, name, ppFunctionAddress, getDriverFunction);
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
    return LookUpExtensionFunction<zeDriverGetExtensionFunctionAddressCommand>(
        hDriver, name, ppFunctionAddress, [&] {
          return g_DispatchTable.zeDriverGetExtensionFunctionAddress.load(
              std::memory_order_acquire)(hDriver, name, ppFunctionAddress);
        });
  });
}

ze_result_t ZE_APICALL Wrapper_zesDriverGetExtensionFunctionAddress(
    zes_driver_handle_t hDriver, const char* name, void** ppFunctionAddress) noexcept {
  static constexpr char command[] = "zesDriverGetExtensionFunctionAddress";
  return InvokeRecorderOrDie(command, [&] {
    return LookUpExtensionFunction<zesDriverGetExtensionFunctionAddressCommand>(
        hDriver, name, ppFunctionAddress, [&] {
          return g_DispatchTable.zesDriverGetExtensionFunctionAddress.load(
              std::memory_order_acquire)(hDriver, name, ppFunctionAddress);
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
