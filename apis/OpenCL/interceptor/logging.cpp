// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "logging.h"

#include "log.h"

#include <windows.h>

#include <cstdlib>
#include <filesystem>
#include <mutex>

namespace gits::opencl {

namespace {

std::filesystem::path GetExecutableDirectory() {
  char path[MAX_PATH] = {};
  GetModuleFileNameA(nullptr, path, MAX_PATH);
  return std::filesystem::path(path).parent_path();
}

} // namespace

void EnsureLoggingInitialized() {
  // TODO: Move logger initialization to the OpenCL recorder once it owns
  // configuration and can apply thresholdLogLevel and logToConsole.
  static std::once_flag initializationFlag;
  std::call_once(initializationFlag, [] {
    // Intercepted calls are logged at TRACE and are all this library reports.
    log::Initialize(LogLevel::TRACE);
    log::AddFileAppender(GetExecutableDirectory());
  });
}

void LogCommandName(const char* name) noexcept {
  // TODO: Remove name-only call logging when layers or the recorder consume
  // intercepted calls.
  EnsureLoggingInitialized();
  LOG_TRACE << name;
}

[[noreturn]] void FatalError(const char* action, const char* details) noexcept {
  try {
    EnsureLoggingInitialized();
    LOG_ERROR << "Failure during " << action << ": " << details;
  } catch (...) {
  }
  std::abort();
}

} // namespace gits::opencl
