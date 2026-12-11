// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandIdsAuto.h"

#include <cstdint>

namespace gits::opencl {

// The numbers of the kernel launches of a stream, which the layers that select launches share,
// such as the Dump plugin and subcapture. Launch N is the N-th call of clEnqueueNDRangeKernel
// in the stream, across all queues and threads, whatever it returned: a failed launch takes a
// number too, so that the numbers of a recording and its replay stay the same when a launch
// fails in only one of them. clEnqueueTask is not a launch.
inline bool IsLaunch(CommandId id) {
  return id == CommandId::ID_CLENQUEUENDRANGEKERNEL;
}

class LaunchCounter {
public:
  // Counts the command `id` in the order of the stream. Returns its number if it is a launch,
  // or 0.
  uint64_t Count(CommandId id) {
    return IsLaunch(id) ? ++m_Launches : 0;
  }

  // The number of launches counted.
  uint64_t Launches() const {
    return m_Launches;
  }

private:
  uint64_t m_Launches{};
};

} // namespace gits::opencl
