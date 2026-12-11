// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Access to the real OpenCL library, which is the Khronos ICD loader installed in the
// Windows system directory. This implements the hook the dispatch table resolves the
// library's exports through.

#include "driverExports.h"
#include "logging.h"

#include <windows.h>

#include <string>

namespace gits::opencl {

namespace {

// Loads the real library by its full path. Loading it by bare name would find this
// interceptor, which the application loaded under the same name.
HMODULE LoadRealLibrary() noexcept {
  char systemDirectory[MAX_PATH] = {};
  const UINT length = GetSystemDirectoryA(systemDirectory, MAX_PATH);
  if (length == 0 || length >= MAX_PATH) {
    FatalError("real OpenCL library lookup", "Could not locate the Windows system directory");
  }

  const std::string realPath = std::string(systemDirectory) + "\\OpenCL.dll";
  const HMODULE realLibrary = LoadLibraryA(realPath.c_str());
  if (realLibrary == nullptr) {
    const std::string details =
        "Could not load \"" + realPath + "\" (error " + std::to_string(GetLastError()) + ")";
    FatalError("real OpenCL library loading", details.c_str());
  }
  return realLibrary;
}

} // namespace

void* dispatch::GetDriverExport(const char* name) {
  // Loaded on the first call rather than when this library is loaded: the Windows loader
  // lock is held then. It stays loaded for the lifetime of the process.
  static const HMODULE realLibrary = LoadRealLibrary();
  return reinterpret_cast<void*>(GetProcAddress(realLibrary, name));
}

} // namespace gits::opencl
