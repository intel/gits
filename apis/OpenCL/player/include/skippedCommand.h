// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"

namespace gits::opencl {

// Enqueues a marker on `queue` in the place of a command that a layer of the player skipped
// (Command::m_Skip), and returns what the driver returned. The marker waits for the wait list
// of the command and gives out its event in `event`: an event of the queue, with profiling
// information on a queue that profiles. A marker without a wait list would wait for all
// commands enqueued before it, which on an out-of-order queue the command did not, and the
// host may complete what one of those waits for only after the command completed. So with an
// empty wait list the marker waits for a user event that is already complete.
cl_int EnqueueSkippedCommand(cl_command_queue queue,
                             cl_uint numEvents,
                             const cl_event* waitList,
                             cl_event* event);

} // namespace gits::opencl
