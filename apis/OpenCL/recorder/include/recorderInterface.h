// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// The interface between the OpenCL recorder and the libraries the calls of an application
// arrive through: the interceptor, which stands in for the OpenCL library, and the layer,
// which the ICD loader loads. Each obtains the recorder with GITSRecorderOpenCL, tells it
// where the real functions are, and forwards every call to the recorder's wrapper of the
// command.
//
// The recorder forwards to the real functions of one of the two: the first that tells it
// where they are. A library that comes later is told so. It may still forward to the
// recorder the calls the recorder has not handled: those of an interceptor, which come
// from the application. The calls a layer receives may have been through the recorder
// on their way to the OpenCL library, and forwarding them would handle them twice.

#pragma once

#if defined(_WIN32)
#define OPENCL_RECORDER_CALL __stdcall
#define OPENCL_RECORDER_EXPORT
#else
#define OPENCL_RECORDER_CALL
#define OPENCL_RECORDER_EXPORT __attribute__((visibility("default")))
#endif

namespace gits::opencl {

// Returns the real function of the command `name`, or null if the library that set the
// lookup has none. The interceptor and the layer have the functions that are available
// without asking the OpenCL library for them by name; the recorder obtains every other
// function through clGetExtensionFunctionAddress and
// clGetExtensionFunctionAddressForPlatform, which it gets from here like any other
// command. `name` is a non-null, null-terminated string.
// The function is called from any thread and for as long as the process runs.
using RealFunctionLookup = void*(OPENCL_RECORDER_CALL*)(const char* name);

// What the recorder answers a library that tells it where the real functions are.
enum class LookupResult {
  // The recorder forwards to the functions of the lookup.
  Accepted,
  // The recorder keeps forwarding to the functions of the lookup that another library
  // of the process gave it first. Its wrappers work for the caller as well.
  AnotherInUse,
  // The recorder cannot handle the calls of the caller: an argument is null, or another
  // copy of the GITS recorder library handles the OpenCL calls of the process. The
  // caller must not forward calls to the recorder.
  Refused,
};

class IRecorder {
public:
  virtual ~IRecorder() = default;

  // Makes the recorder forward to the real functions `lookup` returns, unless it forwards
  // to those of another lookup already. The interceptor or the layer calls it before it
  // asks for a wrapper, and gives in `caller` the name the log refers to it by, such as
  // "interceptor". The reason for an answer other than LookupResult::Accepted is logged.
  virtual LookupResult SetRealFunctionLookup(const char* caller,
                                             RealFunctionLookup lookup) noexcept = 0;

  // Returns the recorder's wrapper of the command `name`, which has the type of the
  // command and stays valid for as long as the process runs. `name` is a non-null,
  // null-terminated string. Returns null for a name the recorder has no wrapper for, and,
  // with the reason logged, before the recorder has accepted a lookup.
  virtual void* GetWrapper(const char* name) noexcept = 0;

  // Write `message`, a non-null, null-terminated string, to the GITS log, which the
  // recorder owns: the interceptor and the layer have no log of their own.
  virtual void LogInfo(const char* message) noexcept = 0;
  virtual void LogWarning(const char* message) noexcept = 0;
};

} // namespace gits::opencl

extern "C" OPENCL_RECORDER_EXPORT gits::opencl::IRecorder* OPENCL_RECORDER_CALL
GITSRecorderOpenCL();
