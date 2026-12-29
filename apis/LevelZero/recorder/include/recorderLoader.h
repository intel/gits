// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// What a library the calls of an application arrive through uses to load the recorder
// library. `library` names the one reporting, as in the recorder's log.

#pragma once

#include "gitsLoader.h"
#include "recorderInterface.h"

#include <windows.h>

#include <cstdlib>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace gits::levelzero {

// The recorder owns logging, and a failure here may be a failure to load it, so the
// failure is reported on the standard error stream and to an attached debugger.
[[noreturn]] inline void FatalLoaderError(const char* library,
                                          const char* action,
                                          const char* details) noexcept {
  try {
    const std::string message = std::string("GITS Level Zero ") + library + ": failure during " +
                                action + ": " + details + "\n";
    std::cerr << message << std::flush;
    OutputDebugStringA(message.c_str());
  } catch (...) {
  }
  std::abort();
}

// Keeps the library that contains `address` loaded for as long as the process runs.
// Throws std::runtime_error if `address` is in no library.
inline void KeepLibraryLoaded(const void* address) {
  HMODULE library = nullptr;
  if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                          static_cast<LPCSTR>(address), &library)) {
    throw std::runtime_error("Could not keep a library loaded for the life of the process "
                             "(error " +
                             std::to_string(GetLastError()) + ")");
  }
}

struct LoadedRecorder {
  IRecorder& Recorder;
  // The real Level Zero loader the configuration names (Common.Recorder.LibL0).
  std::filesystem::path RealLoader;
};

// Loads the GITS recorder library and returns its Level Zero recorder. Both the recorder
// library and the library calling this then stay loaded for as long as the process runs:
// the application may call the wrappers the recorder returned to it at any time, and the
// recorder asks the calling library for the real functions when it needs them. Throws
// std::runtime_error on failure.
inline LoadedRecorder LoadRecorder() {
  KeepLibraryLoaded(reinterpret_cast<const void*>(&LoadRecorder));
  // Never destroyed, which would unload the recorder library.
  auto* loader = new CGitsLoader("GITSRecorderLevelZero");
  auto* recorder = static_cast<IRecorder*>(loader->GetRecorderWrapperPtr());
  if (recorder == nullptr) {
    throw std::runtime_error("The GITS recorder library returned no Level Zero recorder");
  }
  return {*recorder, loader->GetConfiguration().common.recorder.libL0};
}

} // namespace gits::levelzero
