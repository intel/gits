// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "interceptorExports.h"

#include <windows.h>

namespace gits::opencl {

void* GetInterceptorProcAddress(const char* name) {
  // Look the module up by an address inside it: its file name is that of the real OpenCL
  // library, which is loaded into the process as well.
  HMODULE interceptorModule = nullptr;
  if (!GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS,
                          reinterpret_cast<LPCSTR>(&GetInterceptorProcAddress),
                          &interceptorModule)) {
    return nullptr;
  }

  void* procAddress = reinterpret_cast<void*>(GetProcAddress(interceptorModule, name));
  FreeLibrary(interceptorModule);
  return procAddress;
}

} // namespace gits::opencl
