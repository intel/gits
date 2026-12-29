// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <cstdint>

namespace gits::levelzero {

// Records that the application called `name`, a command that is not enabled for capture,
// and warns about the command once per name. The stream gets a marker at the position
// `key`, which the wrapper reserved with CaptureManager::CreateCommandKey() before it
// called the driver. Call it after the driver returned, and only when RecordingEnabled().
void ReportUnsupportedCommand(const char* name, uint64_t key);

} // namespace gits::levelzero
