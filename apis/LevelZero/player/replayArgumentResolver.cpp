// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "replayArgumentResolver.h"

#include "allocationMapService.h"
#include "handleMapService.h"

namespace gits::levelzero {

void* ReplayArgumentResolver::ResolveHandle(std::type_index /*type*/, GITSKey key) {
  return HandleMapService::Get().GetHandle(key);
}

void* ReplayArgumentResolver::ResolveAddress(uint64_t address, size_t size) {
  return AllocationMapService::Get().Use(address, size);
}

} // namespace gits::levelzero
