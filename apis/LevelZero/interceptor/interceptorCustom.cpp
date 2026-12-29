// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "interceptorCustom.h"

#include "dynamic_linker.h"
#include "recorderInterface.h"
#include "recorderLoader.h"

#include <windows.h>

#include <exception>
#include <filesystem>
#include <stdexcept>
#include <string>

namespace gits::levelzero {

namespace {

// The name the recorder's log and the reports of failures refer to this library by.
constexpr char INTERCEPTOR[] = "interceptor";

// The real Level Zero loader. It stays loaded for as long as the process runs.
dl::SharedObject g_RealLoader = nullptr;

std::filesystem::path SystemDirectory() {
  char systemDirectory[MAX_PATH] = {};
  const UINT length = GetSystemDirectoryA(systemDirectory, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    throw std::runtime_error("Could not locate the Windows system directory");
  }
  return systemDirectory;
}

HMODULE ThisLibrary() {
  HMODULE library = nullptr;
  if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                              GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                          reinterpret_cast<LPCSTR>(&ThisLibrary), &library)) {
    throw std::runtime_error("Could not identify the interceptor library (error " +
                             std::to_string(GetLastError()) + ")");
  }
  return library;
}

// Opens the real loader at `configured`, Common.Recorder.LibL0 of the configuration. A
// name without a directory is opened from the Windows system directory: this library
// carries the name of the loader, and the directory of the application, where it is
// placed, comes first when Windows searches for a library by name.
dl::SharedObject OpenRealLoader(std::filesystem::path configured) {
  if (!configured.has_parent_path()) {
    configured = SystemDirectory() / configured;
  }
  const std::string path = configured.string();
  const dl::SharedObject loader = dl::open_library(path.c_str());
  if (loader == nullptr) {
    throw std::runtime_error("Could not load the real Level Zero loader \"" + path +
                             "\": " + dl::last_error() +
                             ". Install a Level Zero driver, or set Common.Recorder.LibL0 "
                             "to the path of the Level Zero loader.");
  }
  if (reinterpret_cast<HMODULE>(loader) == ThisLibrary()) {
    throw std::runtime_error("Common.Recorder.LibL0 names the GITS Level Zero interceptor \"" +
                             path + "\" instead of the real Level Zero loader.");
  }
  return loader;
}

void* LEVELZERO_RECORDER_CALL FindRealFunction(const char* name) {
  return dl::load_symbol(g_RealLoader, name);
}

IRecorder& AttachToRecorder() {
  const LoadedRecorder loaded = LoadRecorder();
  g_RealLoader = OpenRealLoader(loaded.RealLoader);
  switch (loaded.Recorder.SetRealFunctionLookup(INTERCEPTOR, &FindRealFunction)) {
  case LookupResult::Accepted:
    break;
  case LookupResult::AnotherInUse:
    // The calls arriving here come from the application, so the recorder has not handled
    // them yet, whichever library its real functions come from.
    loaded.Recorder.LogWarning("The Level Zero interceptor forwards the calls it receives "
                               "to the GITS recorder all the same. Each call is still "
                               "handled once.");
    break;
  case LookupResult::Refused:
    // Every exported command forwards to a wrapper of the recorder, so there is nothing
    // the interceptor can do with the calls instead.
    throw std::runtime_error("The Level Zero recorder did not accept the interceptor; the "
                             "GITS log has the reason");
  }
  return loaded.Recorder;
}

IRecorder& GetRecorder() {
  // Loaded on the first call rather than when this library is loaded: the Windows loader
  // lock is held then.
  static IRecorder& recorder = AttachToRecorder();
  return recorder;
}

// Returns what `lookUp` returns. The exported commands call it, so an exception that leaves
// it, which is a failure to load the recorder, ends the process.
template <typename LookUp>
void* LookUpOrDie(LookUp&& lookUp) noexcept {
  try {
    return lookUp();
  } catch (const std::exception& exception) {
    FatalLoaderError(INTERCEPTOR, "recorder loading", exception.what());
  } catch (...) {
    FatalLoaderError(INTERCEPTOR, "recorder loading", "Unknown error");
  }
}

} // namespace

void* GetRecorderWrapper(const char* name) noexcept {
  return LookUpOrDie([name] {
    void* wrapper = GetRecorder().GetWrapper(name);
    if (wrapper == nullptr) {
      FatalLoaderError(INTERCEPTOR, "recorder wrapper lookup", name);
    }
    return wrapper;
  });
}

void* GetRealLoaderFunction(const char* name) noexcept {
  return LookUpOrDie([name] {
    IRecorder& recorder = GetRecorder();
    void* function = dl::load_symbol(g_RealLoader, name);
    if (function == nullptr) {
      recorder.LogWarning((std::string("Level Zero loader function ") + name +
                           " is unavailable: the real Level Zero loader does not export "
                           "it. Calls to it fail.")
                              .c_str());
    }
    return function;
  });
}

bool IsProcessEnding() noexcept {
  using DllShutdownInProgress = BOOLEAN(NTAPI*)();
  static const auto dllShutdownInProgress = reinterpret_cast<DllShutdownInProgress>(
      GetProcAddress(GetModuleHandleA("ntdll.dll"), "RtlDllShutdownInProgress"));
  return dllShutdownInProgress != nullptr && dllShutdownInProgress() != FALSE;
}

} // namespace gits::levelzero
