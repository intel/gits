// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "handleMapService.h"

namespace gits::opencl {

HandleMapService& HandleMapService::Get() {
  static HandleMapService* instance = new HandleMapService();
  return *instance;
}

GITSKey HandleMapService::TryGetKeyLocked(std::size_t typeIndex, uint64_t handle) const {
  const auto& handleToKey = m_ByType[typeIndex];
  const auto it = handleToKey.find(handle);
  return it != handleToKey.end() ? it->second : 0;
}

GITSKey HandleMapService::GetOrSetKeyLocked(std::size_t typeIndex, uint64_t handle, GITSKey key) {
  return m_ByType[typeIndex].try_emplace(handle, key).first->second;
}

void HandleMapService::RemoveHandleLocked(std::size_t typeIndex, uint64_t handle, GITSKey key) {
  auto& handleToKey = m_ByType[typeIndex];
  const auto it = handleToKey.find(handle);
  if (it != handleToKey.end() && it->second == key) {
    handleToKey.erase(it);
  }
}

} // namespace gits::opencl
