// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "usmMemoryService.h"

#include <utility>
#include <vector>

namespace gits::opencl {

// The allocations the capture points of each call of a thread that is in its wrapper reserved,
// the innermost call last: the driver may run a callback of the application during a call, whose
// calls reserve memory of their own (see UsmReservation in usmMemoryCapture.h).
class UsmCallReservations {
public:
  // A call that reserved `reserved` entered its wrapper.
  void Enter(UsmMemoryService::Captured reserved) {
    m_Calls.push_back(std::move(reserved));
  }

  // The reservations of the innermost call, for the call that follows what its commands write.
  UsmMemoryService::Captured TakeInnermost() {
    return m_Calls.empty() ? UsmMemoryService::Captured{} : std::exchange(m_Calls.back(), {});
  }

  // The innermost call leaves its wrapper, and `usm` drops what it still reserves.
  void Leave(UsmMemoryService& usm) {
    const UsmMemoryService::Captured reserved = std::move(m_Calls.back());
    m_Calls.pop_back();
    if (!reserved.empty()) {
      usm.Unreserve(reserved);
    }
  }

private:
  std::vector<UsmMemoryService::Captured> m_Calls;
};

} // namespace gits::opencl
