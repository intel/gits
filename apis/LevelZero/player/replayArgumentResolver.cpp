// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "replayArgumentResolver.h"

#include "allocationMapService.h"
#include "commandIdMapService.h"
#include "handleMapService.h"

namespace gits::levelzero {

void* ReplayArgumentResolver::ResolveHandle(std::type_index /*type*/, GITSKey key) {
  return HandleMapService::Get().GetHandle(key);
}

void* ReplayArgumentResolver::ResolveAddress(uint64_t address, size_t size) {
  return AllocationMapService::Get().Use(address, size);
}

uint64_t ReplayArgumentResolver::TranslateStoredAddress(uint64_t value) {
  return AllocationMapService::Get().TranslateStoredAddress(value);
}

uint64_t ReplayArgumentResolver::ResolveCommandId(uint64_t id) {
  return CommandIdMapService::Get().Translate(CommandList(), id);
}

} // namespace gits::levelzero
