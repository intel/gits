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

// The resolver of the runners: the handles of the objects come from HandleMapService, the
// addresses of memory from AllocationMapService, and the identifiers of mutable commands
// from CommandIdMapService.
class ReplayArgumentResolver : public ArgumentResolver {
public:
  void* ResolveHandle(std::type_index type, GITSKey key) override;
  void* ResolveAddress(uint64_t address, size_t size) override;
  uint64_t TranslateStoredAddress(uint64_t value) override;
  uint64_t ResolveCommandId(uint64_t id) override;
};

} // namespace gits::levelzero
