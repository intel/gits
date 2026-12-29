// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "handleMapService.h"

#include "log.h"

#include <stdexcept>

namespace gits::levelzero {

HandleMapService& HandleMapService::Get() {
  static HandleMapService instance;
  return instance;
}

void* HandleMapService::GetHandle(GITSKey key) const {
  if (key == 0) {
    return nullptr;
  }
  const auto it = m_Handles.find(key);
  if (it == m_Handles.end()) {
    throw std::runtime_error("The Level Zero object with the key " + std::to_string(key) +
                             " has no handle: no command created or returned it.");
  }
  return it->second;
}

void HandleMapService::SetHandle(GITSKey key, void* handle) {
  m_Handles[key] = handle;
}

void HandleMapService::RemoveHandle(GITSKey key) {
  m_Handles.erase(key);
}

void HandleMapService::ReportMissingHandles(const char* command) {
  if (m_ReportedCommands.insert(command).second) {
    LOG_WARNING << command << " found fewer objects in the replay than when the stream was "
                << "recorded; the commands of the stream that use the others will fail.";
  }
}

} // namespace gits::levelzero
