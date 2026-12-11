// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

namespace gits::opencl::dispatch {

// Implemented by each binary that links the dispatch table. Returns the real function of
// the command `name` that the binary has without asking the OpenCL library for it by name,
// such as a function the library exports, or null if it has none.
void* GetRealFunction(const char* name);

} // namespace gits::opencl::dispatch
