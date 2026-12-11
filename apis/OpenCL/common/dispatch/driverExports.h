// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

namespace gits::opencl::dispatch {

// Implemented by each binary that links the dispatch table, using its own loader. Returns
// the function the real OpenCL library exports under `name`, or null if it exports none.
void* GetDriverExport(const char* name);

} // namespace gits::opencl::dispatch
