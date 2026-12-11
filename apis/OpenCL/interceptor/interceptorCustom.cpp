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

namespace gits::opencl {

namespace {

// The name the recorder's log and the reports of failures refer to this library by.
constexpr char INTERCEPTOR[] = "interceptor";

// The real OpenCL library. It stays loaded for as long as the process runs.
dl::SharedObject g_RealLibrary = nullptr;

dl::SharedObject OpenRealLibrary() {
  // This library carries the name of the real one, which is therefore opened by its full
  // path.
  char systemDirectory[MAX_PATH] = {};
  const UINT length = GetSystemDirectoryA(systemDirectory, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    throw std::runtime_error("Could not locate the Windows system directory");
  }
  const std::string path = (std::filesystem::path(systemDirectory) / "OpenCL.dll").string();
  const dl::SharedObject library = dl::open_library(path.c_str());
  if (library == nullptr) {
    throw std::runtime_error("Could not load the real OpenCL library \"" + path +
                             "\": " + dl::last_error());
  }
  return library;
}

void* OPENCL_RECORDER_CALL FindRealFunction(const char* name) {
  return dl::load_symbol(g_RealLibrary, name);
}

IRecorder& AttachToRecorder() {
  IRecorder& recorder = LoadRecorder();
  g_RealLibrary = OpenRealLibrary();
  switch (recorder.SetRealFunctionLookup(INTERCEPTOR, &FindRealFunction)) {
  case LookupResult::Accepted:
    break;
  case LookupResult::AnotherInUse:
    // The calls arriving here come from the application, so the recorder has not handled
    // them yet, whichever library its real functions come from.
    recorder.LogWarning("The OpenCL interceptor forwards the calls it receives to the GITS "
                        "recorder all the same. Each call is still handled once.");
    break;
  case LookupResult::Refused:
    // Every exported command forwards to a wrapper of the recorder, so there is nothing
    // the interceptor can do with the calls instead.
    throw std::runtime_error("The OpenCL recorder did not accept the interceptor; the GITS "
                             "log has the reason");
  }
  return recorder;
}

IRecorder& GetRecorder() {
  // Loaded on the first call rather than when this library is loaded: the Windows loader
  // lock is held then.
  static IRecorder& recorder = AttachToRecorder();
  return recorder;
}

} // namespace

void* GetRecorderWrapper(const char* name) noexcept {
  try {
    void* wrapper = GetRecorder().GetWrapper(name);
    if (wrapper == nullptr) {
      FatalLoaderError(INTERCEPTOR, "recorder wrapper lookup", name);
    }
    return wrapper;
  } catch (const std::exception& exception) {
    FatalLoaderError(INTERCEPTOR, "recorder loading", exception.what());
  } catch (...) {
    FatalLoaderError(INTERCEPTOR, "recorder loading", "Unknown error");
  }
}

} // namespace gits::opencl
