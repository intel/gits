// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

// Marks a definition as one of the OpenCL entry points this library provides. On Windows
// the generated interceptorAuto.def exports them.
#define CL_INTERCEPTOR_EXPORT extern "C"

namespace gits::opencl {

// Returns the trampoline this library exports under `name`, or null if it exports none.
void* GetInterceptorProcAddress(const char* name);

} // namespace gits::opencl
