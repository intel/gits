// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "interceptorCustom.h"

#include "dynamic_linker.h"
#include "gitsLoader.h"
#include "recorderInterface.h"

#include <windows.h>

#include <cstdlib>
#include <exception>
#include <filesystem>
#include <iostream>
#include <stdexcept>
#include <string>

namespace gits::opencl {

namespace {

// The recorder owns logging, and a failure here may be a failure to load it, so the
// failure is reported on the standard error stream and to an attached debugger.
[[noreturn]] void FatalError(const char* action, const char* details) noexcept {
  try {
    const std::string message =
        std::string("GITS OpenCL interceptor: failure during ") + action + ": " + details + "\n";
    std::cerr << message << std::flush;
    OutputDebugStringA(message.c_str());
  } catch (...) {
  }
  std::abort();
}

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

IRecorder& LoadRecorder() {
  // Never destroyed, which would unload the recorder: the application may call the
  // wrappers the recorder returned to it for as long as the process runs.
  auto* loader = new CGitsLoader("GITSRecorderOpenCL");
  auto* recorder = static_cast<IRecorder*>(loader->GetRecorderWrapperPtr());
  if (recorder == nullptr) {
    throw std::runtime_error("The GITS recorder library returned no OpenCL recorder");
  }
  g_RealLibrary = OpenRealLibrary();
  if (!recorder->SetRealFunctionLookup(&FindRealFunction)) {
    throw std::runtime_error("The OpenCL recorder did not accept the real OpenCL library; "
                             "the GITS log has the reason");
  }
  return *recorder;
}

IRecorder& GetRecorder() {
  // Loaded on the first call rather than when this library is loaded: the Windows loader
  // lock is held then.
  static IRecorder& recorder = LoadRecorder();
  return recorder;
}

} // namespace

void* GetRecorderWrapper(const char* name) noexcept {
  try {
    void* wrapper = GetRecorder().GetWrapper(name);
    if (wrapper == nullptr) {
      FatalError("recorder wrapper lookup", name);
    }
    return wrapper;
  } catch (const std::exception& exception) {
    FatalError("recorder loading", exception.what());
  } catch (...) {
    FatalError("recorder loading", "Unknown error");
  }
}

} // namespace gits::opencl
