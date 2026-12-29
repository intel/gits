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

// As an exception left the wrapper of `command`: releases the submission lock the calling thread
// holds (see CaptureManager::LockSubmission), and skips in the stream the command keys it
// reserved and did not record. The stream is written in the order of the keys, so it would end
// at the first of them.
void RecoverFromException(const char* command) noexcept;

// The state belongs to the caller of the __try block, not the unwound wrapper body.
// Reset it explicitly to cancel reservations and undo pending frees even under /EHsc.
template <typename... State>
void RecoverWrapper(const char* command, State&... state) noexcept {
  ((state = {}), ...);
  RecoverFromException(command);
}

// Runs `callable`, the body of the wrapper of `command`. A structured exception, which the
// driver or a read of the application's memory raises, passes through the wrapper to the
// handler of the application, and the program may go on. The recorder is built with /EHsc,
// which runs no destructors for such exceptions, so only __finally sees them, and only in a
// function without objects to destroy: the results of the wrappers are trivial types.
template <typename Callable, typename... State>
auto InvokeRecoveringFromException(const char* command, Callable& callable, State&&... state) {
  using Result = decltype(callable(state...));
  if constexpr (std::is_void_v<Result>) {
    __try {
      callable(state...);
    } __finally {
      if (AbnormalTermination()) {
        RecoverWrapper(command, state...);
      }
    }
  } else {
    static_assert(std::is_trivial_v<Result>);
    Result result{};
    __try {
      result = callable(state...);
    } __finally {
      if (AbnormalTermination()) {
        RecoverWrapper(command, state...);
      }
    }
    return result;
  }
}

// Runs `callable`, the body of the wrapper of `command`, and returns its result. A wrapper
// is called through a C function pointer, which no C++ exception may leave.
template <typename... State, typename Callable>
decltype(auto) InvokeRecorderOrDie(const char* command, Callable&& callable) noexcept {
  try {
    return InvokeRecoveringFromException(command, callable, State{}...);
  } catch (const std::exception& exception) {
    FatalRecorderError(command, exception.what());
  } catch (...) {
    FatalRecorderError(command, "Unknown error");
  }
}

} // namespace gits::levelzero
