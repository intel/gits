// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "memoryUpdateRunner.h"

#include "allocationMapService.h"
#include "layerAuto.h"
#include "playerManager.h"

#include <algorithm>
#include <cstring>
#include <limits>
#include <stdexcept>
#include <vector>

namespace gits::levelzero {

void UpdateMemory(const MemoryUpdateCommand& command) {
  constexpr uint64_t LAST = std::numeric_limits<uint64_t>::max();
  uint64_t size = 0;
  for (const auto& region : command.m_Regions) {
    if (region.Offset > LAST - command.m_Address ||
        region.Size > LAST - command.m_Address - region.Offset) {
      throw std::runtime_error("A memory update of the stream reaches past the end of the "
                               "address space; the stream is damaged.");
    }
    size = std::max<uint64_t>(size, region.Offset + region.Size);
  }
  if (size == 0) {
    return;
  }
  auto& service = AllocationMapService::Get();
  uint8_t* memory = service.UpdateTarget(command.m_Address, static_cast<size_t>(size));
  const uint8_t* data = command.m_Data.data();
  std::vector<uint8_t> translated;
  for (const auto& region : command.m_Regions) {
    const uint8_t* bytes = data;
    data += region.Size;
    if (!service.TranslatesStoredAddresses()) {
      std::memcpy(memory + region.Offset, bytes, region.Size);
      continue;
    }
    translated.assign(bytes, bytes + region.Size);
    service.TranslateStoredAddresses(command.m_Address + region.Offset, translated.data(),
                                     translated.size());
    std::memcpy(memory + region.Offset, translated.data(), translated.size());
  }
}

void MemoryUpdateRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    UpdateMemory(command);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

} // namespace gits::levelzero
