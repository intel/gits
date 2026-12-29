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

// Fails while a stream is recorded, which would otherwise lack the call of `name`, a command
// that is not enabled for capture: a stream holding it by its name only replays without it
// and can still succeed. It does not fail once the recorder closed, because the stream does not
// get the call then. Call it before the driver, and only when CaptureActive().
void RejectUnsupportedCommand(const char* name);

// Gives the layers, which are the trace and the plugins when no stream is recorded, a marker
// of the call of `name`, a command that is not enabled for capture, and warns about the
// command once per name. `key` is the one the wrapper reserved with
// CaptureManager::CreateCommandKey() before it called the driver. Call it after the driver
// returned, and only when CaptureActive().
void ReportUnsupportedCommand(const char* name, uint64_t key);

} // namespace gits::levelzero
