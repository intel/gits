// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// The interface between the Level Zero recorder and the library the calls of an
// application arrive through: the interceptor, which stands in for the Level Zero loader.
// It obtains the recorder with GITSRecorderLevelZero, tells it where the real functions
// are, and forwards every call of a command to the recorder's wrapper of the command.

#pragma once

#if defined(_WIN32)
#define LEVELZERO_RECORDER_CALL __stdcall
#define LEVELZERO_RECORDER_EXPORT
#else
#define LEVELZERO_RECORDER_CALL
#define LEVELZERO_RECORDER_EXPORT __attribute__((visibility("default")))
#endif

namespace gits::levelzero {

// Returns the real function of the command `name`, or null if the real Level Zero loader
// lacks it. `name` is a non-null, null-terminated string. The function is called from any
// thread and for as long as the process runs.
using RealFunctionLookup = void*(LEVELZERO_RECORDER_CALL*)(const char* name);

// What the recorder answers a library that tells it where the real functions are.
enum class LookupResult {
  // The recorder forwards to the functions of the lookup.
  Accepted,
  // The recorder keeps forwarding to the functions of the lookup that another library of
  // the process gave it first. Its wrappers work for the caller as well.
  AnotherInUse,
  // An argument is null. The caller must not forward calls to the recorder.
  Refused,
};

class IRecorder {
public:
  virtual ~IRecorder() = default;

  // Makes the recorder forward to the real functions `lookup` returns, unless it forwards
  // to those of another lookup already. The caller calls it before it asks for a wrapper,
  // and gives in `caller` the name the log refers to it by, such as "interceptor". The
  // reason for an answer other than LookupResult::Accepted is logged.
  virtual LookupResult SetRealFunctionLookup(const char* caller,
                                             RealFunctionLookup lookup) noexcept = 0;

  // Returns the recorder's wrapper of the command `name`, which has the type of the
  // command and stays valid for as long as the process runs. `name` is a non-null,
  // null-terminated string. Returns null for a name the recorder has no wrapper for, and,
  // with the reason logged, before the recorder has accepted a lookup.
  virtual void* GetWrapper(const char* name) noexcept = 0;

  // Write `message`, a non-null, null-terminated string, to the GITS log, which the
  // recorder owns: the interceptor has no log of its own.
  virtual void LogInfo(const char* message) noexcept = 0;
  virtual void LogWarning(const char* message) noexcept = 0;
};

} // namespace gits::levelzero

extern "C" LEVELZERO_RECORDER_EXPORT gits::levelzero::IRecorder* LEVELZERO_RECORDER_CALL
GITSRecorderLevelZero();
