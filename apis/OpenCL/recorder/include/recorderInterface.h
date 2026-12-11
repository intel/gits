// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// The interface between the OpenCL recorder and the interceptor, the library that stands
// in for the OpenCL library and that the calls of an application arrive through. The
// interceptor obtains the recorder with GITSRecorderOpenCL, tells it where the real
// functions are, and forwards every call to the recorder's wrapper of the command.

#pragma once

#if defined(_WIN32)
#define OPENCL_RECORDER_CALL __stdcall
#define OPENCL_RECORDER_EXPORT
#else
#define OPENCL_RECORDER_CALL
#define OPENCL_RECORDER_EXPORT __attribute__((visibility("default")))
#endif

namespace gits::opencl {

// Returns the real function of the command `name`, or null if the interceptor has none.
// The interceptor has the functions that are available without asking the OpenCL library
// for them by name; the recorder obtains every other function through
// clGetExtensionFunctionAddress and clGetExtensionFunctionAddressForPlatform, which it
// gets from here like any other command. `name` is a non-null, null-terminated string.
// The function is called from any thread and for as long as the process runs.
using RealFunctionLookup = void*(OPENCL_RECORDER_CALL*)(const char* name);

class IRecorder {
public:
  virtual ~IRecorder() = default;

  // Makes the recorder forward to the real functions `lookup` returns. The interceptor
  // calls it before it asks for a wrapper. Returns false, with the reason logged, if
  // `lookup` is null or the recorder already forwards to the functions of another lookup.
  virtual bool SetRealFunctionLookup(RealFunctionLookup lookup) noexcept = 0;

  // Returns the recorder's wrapper of the command `name`, which has the type of the
  // command and stays valid for as long as the process runs. `name` is a non-null,
  // null-terminated string. Returns null for a name the recorder has no wrapper for, and,
  // with the reason logged, before SetRealFunctionLookup has succeeded.
  virtual void* GetWrapper(const char* name) noexcept = 0;
};

} // namespace gits::opencl

extern "C" OPENCL_RECORDER_EXPORT gits::opencl::IRecorder* OPENCL_RECORDER_CALL
GITSRecorderOpenCL();
