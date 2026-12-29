// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// The recorder's wrappers: the functions that stand in for the real functions of the
// Level Zero commands. The interceptor forwards the calls of the application to them, and
// the application gets them in place of the extension functions it asks for.

#pragma once

#include <excpt.h>

#include <exception>
#include <type_traits>

namespace gits::levelzero {

// The wrapper of the command `name`, or null if `name` is not a command of the
// specification.
void* FindRecorderWrapper(const char* name);

// The two sets FindRecorderWrapper looks in: the generated wrappers
// (recorderWrappersAuto.cpp) and those written by hand (recorderWrappersCustom.cpp).
// Both return null for a name that is not in the set.
void* GetGeneratedRecorderWrapper(const char* name);
void* GetCustomRecorderWrapper(const char* name);

// Returns `wrapper` as an untyped pointer. Compiles only if the wrapper has the type
// `Command`, which is meant to be that of the declaration of the wrapped command:
// CheckedWrapper<decltype(&::zeInit)>(&Wrapper_zeInit).
template <typename Command>
void* CheckedWrapper(Command wrapper) noexcept {
  return reinterpret_cast<void*>(wrapper);
}

// Logs that the wrapper of `command` failed because of `details` and ends the process.
[[noreturn]] void FatalRecorderError(const char* command, const char* details) noexcept;

// Skips in the stream the command keys the calling thread reserved and did not record, as an
// exception left the wrapper of `command`. The stream is written in the order of the keys, so
// it would end at the first of them.
void SkipUnrecordedCommandKeys(const char* command) noexcept;

// Runs `callable`, the body of the wrapper of `command`. A structured exception, which the
// driver or a read of the application's memory raises, passes through the wrapper to the
// handler of the application, and the program may go on. The recorder is built with /EHsc,
// which runs no destructors for such exceptions, so only __finally sees them, and only in a
// function without objects to destroy: the results of the wrappers are trivial types.
template <typename Callable>
auto InvokeSkippingKeysOnException(const char* command, Callable& callable) {
  using Result = decltype(callable());
  if constexpr (std::is_void_v<Result>) {
    __try {
      callable();
    } __finally {
      if (AbnormalTermination()) {
        SkipUnrecordedCommandKeys(command);
      }
    }
  } else {
    static_assert(std::is_trivial_v<Result>);
    Result result{};
    __try {
      result = callable();
    } __finally {
      if (AbnormalTermination()) {
        SkipUnrecordedCommandKeys(command);
      }
    }
    return result;
  }
}

// Runs `callable`, the body of the wrapper of `command`, and returns its result. A wrapper
// is called through a C function pointer, which no C++ exception may leave.
template <typename Callable>
decltype(auto) InvokeRecorderOrDie(const char* command, Callable&& callable) noexcept {
  try {
    return InvokeSkippingKeysOnException(command, callable);
  } catch (const std::exception& exception) {
    FatalRecorderError(command, exception.what());
  } catch (...) {
    FatalRecorderError(command, "Unknown error");
  }
}

} // namespace gits::levelzero
