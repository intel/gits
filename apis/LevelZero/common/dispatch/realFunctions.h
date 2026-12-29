// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

namespace gits::levelzero::dispatch {

// Implemented by each binary that links the dispatch table. Returns the real function of
// the command `name`, which the real Level Zero loader exports, or null if the loader
// lacks it.
void* GetRealFunction(const char* name);

} // namespace gits::levelzero::dispatch
