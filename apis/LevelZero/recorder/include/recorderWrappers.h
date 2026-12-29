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

#include <exception>
#include <utility>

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

// Logs a call of the command `name`.
void LogCommandName(const char* name);

// Logs that the wrapper of `command` failed because of `details` and ends the process.
[[noreturn]] void FatalRecorderError(const char* command, const char* details) noexcept;

// Runs `callable`, the body of the wrapper of `command`, and returns its result. A wrapper
// is called through a C function pointer, which no C++ exception may leave.
template <typename Callable>
decltype(auto) InvokeRecorderOrDie(const char* command, Callable&& callable) noexcept {
  try {
    return std::forward<Callable>(callable)();
  } catch (const std::exception& exception) {
    FatalRecorderError(command, exception.what());
  } catch (...) {
    FatalRecorderError(command, "Unknown error");
  }
}

} // namespace gits::levelzero
