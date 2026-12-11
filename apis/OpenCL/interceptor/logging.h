// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Logging of the interceptor while it forwards calls straight to the real OpenCL library.
// The logger setup belongs to the recorder, which owns the configuration; the interceptor
// initializes it itself only as long as it does not load a recorder.

#pragma once

namespace gits::opencl {

void EnsureLoggingInitialized();

// Logs an intercepted call. Never throws, so trampolines can call it at the C boundary.
void LogCommandName(const char* name) noexcept;

// Logs the failure and aborts the process.
[[noreturn]] void FatalError(const char* action, const char* details) noexcept;

} // namespace gits::opencl
