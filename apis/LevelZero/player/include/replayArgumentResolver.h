// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "argumentResolver.h"

namespace gits::levelzero {

// The resolver of the runners: the handles of the objects come from HandleMapService. The
// player does not map the memory of a stream to the replay yet, so an address other than
// null is refused.
class ReplayArgumentResolver : public ArgumentResolver {
public:
  void* ResolveHandle(std::type_index type, GITSKey key) override;
  void* ResolveAddress(uint64_t address) override;
};

} // namespace gits::levelzero
