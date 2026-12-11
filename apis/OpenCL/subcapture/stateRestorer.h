// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "stateTracker.h"

#include <cstdint>
#include <functional>
#include <utility>
#include <vector>

namespace gits::opencl {

// Writes the state a range of launches starts with to the subcapture, between the markers of
// a state restore, at the place in the stream the replay reached: the objects as `tracker`
// holds them, under the keys of the stream, and the contents of their memory, which it reads
// back from the driver after the queues finished. `threadId` is the thread of the commands it
// synthesizes. The contents of a memory object are restored if `restoreContents` says so.
//
// Throws std::runtime_error for state RestoreState cannot restore.
void CheckRestorable(const StateTracker& tracker);

// Throws std::runtime_error for state it cannot restore, before it writes anything.
void RestoreState(const StateTracker& tracker,
                  uint32_t threadId,
                  const std::function<bool(GITSKey)>& restoreContents);

// Writes what completes the work of the range after its last launch: the returns of the
// blocking calls that did not return yet, `pendingCalls` by thread and key, then a finish of
// every queue, on the thread `threadId`.
void EndRange(const StateTracker& tracker,
              uint32_t threadId,
              const std::vector<std::pair<uint32_t, uint64_t>>& pendingCalls);

} // namespace gits::opencl
