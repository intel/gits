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
#include <set>
#include <utility>
#include <vector>

namespace gits::opencl {

// Writes the state a range starts with to the subcapture, at the place in the stream the replay
// reached: the objects as `tracker` holds them, under the keys of the stream, and the contents
// of their memory, which it reads back from the driver after the queues finished. `threadId` is
// the thread of the commands it synthesizes. The contents of a memory object are restored if
// `restoreContents` says so. The API that owns the memory of a memory object made of an object
// of OpenGL, or of imported memory, restores its contents.
//
// Throws std::runtime_error for state RestoreState cannot restore.
void CheckRestorable(const StateTracker& tracker);
// In a stream shared with another API, also throws std::runtime_error for objects made of the
// objects of that API that the subcapture does not restore, which that API reports in
// stream::SubcaptureSession before, and requires the memory of imported memory objects restored.
void CheckSharedRestorable(const StateTracker& tracker);
// Throws std::runtime_error for an object of another API that the range makes an OpenCL object
// of (SubcaptureAnalysis::Imported) and that the subcapture does not restore, which that API
// reports in stream::SubcaptureSession before.
void CheckImportedRestorable(const std::set<stream::ObjectId>& objects);

// Completes the work of every queue in the replay, after it gave back the memory objects it had
// acquired from OpenGL or as external memory, so that the API that owns their memory reads it
// back.
void PrepareRestoreState(const StateTracker& tracker);

// Writes the state, between the markers of a state restore with `markers`; without, the
// subcapture session writes them around the state of all APIs. Acquires the memory objects
// PrepareRestoreState gave back again, in the replay and in the subcapture.
void RestoreState(const StateTracker& tracker,
                  uint32_t threadId,
                  const std::function<bool(GITSKey)>& restoreContents,
                  bool markers);

// Writes what completes the work of the range after its last launch: the returns of the
// blocking calls that did not return yet, `pendingCalls` by thread and key, then a finish of
// every queue, on the thread `threadId`.
void EndRange(const StateTracker& tracker,
              uint32_t threadId,
              const std::vector<std::pair<uint32_t, uint64_t>>& pendingCalls);

} // namespace gits::opencl
