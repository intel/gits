// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

namespace gits::opencl {

// Returns the recorder's wrapper of the command `name`, which a trampoline forwards its
// calls to. The first call loads the recorder and gives it the functions of the real
// OpenCL library to forward to. Never returns null: a failure is reported and ends the
// process.
void* GetRecorderWrapper(const char* name) noexcept;

} // namespace gits::opencl
