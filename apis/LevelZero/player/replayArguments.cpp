// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "replayArguments.h"

#include "allocationMapService.h"
#include "externalHandleService.h"

#include <stdexcept>
#include <string>

namespace gits::levelzero {

const void* ResolveFillPattern(ArgumentResolver& resolver,
                               const MemoryArgument& destination,
                               const ArrayArgument<uint8_t>& pattern) {
  if (!pattern.HasValue) {
    return nullptr;
  }
  const size_t size = pattern.Data.size();
  if (size == 0) {
    return resolver.Allocate<uint8_t>(0);
  }
  const auto& service = AllocationMapService::Get();
  if (size < sizeof(uint64_t) || destination.Value == 0 || !service.TranslatesStoredAddresses()) {
    return pattern.Data.data();
  }
  auto* replay = ResolveOutput(resolver, pattern, size);
  service.TranslateStoredAddresses(destination.Value, replay, size);
  return replay;
}

void* ReplayedExport(uint64_t exportKey) {
  void* const handle = stream::ExternalHandleService::Get().GetReplayedExport(exportKey);
  if (handle == nullptr) {
    throw std::runtime_error("The stream passes Level Zero a Windows handle that the command " +
                             std::to_string(exportKey) +
                             " exported, and that command exported no handle in the replay.");
  }
  return handle;
}

} // namespace gits::levelzero
