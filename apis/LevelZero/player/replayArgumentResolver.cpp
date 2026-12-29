// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "replayArgumentResolver.h"

#include "handleMapService.h"

#include <stdexcept>

namespace gits::levelzero {

void* ReplayArgumentResolver::ResolveHandle(std::type_index /*type*/, GITSKey key) {
  return HandleMapService::Get().GetHandle(key);
}

void* ReplayArgumentResolver::ResolveAddress(uint64_t address) {
  if (address == 0) {
    return nullptr;
  }
  throw std::runtime_error("GITS can't replay the Level Zero commands that use memory yet. To "
                           "decode the stream without a Level Zero driver, set "
                           "Common.Player.Execute to false.");
}

} // namespace gits::levelzero
