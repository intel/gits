// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "referenceCountService.h"

namespace gits::opencl {

ReferenceCountService& ReferenceCountService::Get() {
  static ReferenceCountService* instance = new ReferenceCountService();
  return *instance;
}

void ReferenceCountService::Create(GITSKey key) {
  const std::lock_guard lock(m_Mutex);
  m_Counts[key] = 1;
}

void ReferenceCountService::Retain(GITSKey key) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Counts.find(key);
  if (it != m_Counts.end()) {
    ++it->second;
  }
}

bool ReferenceCountService::Release(GITSKey key) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Counts.find(key);
  if (it == m_Counts.end() || --it->second != 0) {
    return false;
  }
  m_Counts.erase(it);
  return true;
}

bool ReferenceCountService::IsCounted(GITSKey key) {
  const std::lock_guard lock(m_Mutex);
  return m_Counts.contains(key);
}

void ReferenceCountService::HoldParent(GITSKey key, GITSKey parent) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Counts.find(parent);
  if (it == m_Counts.end() || !m_Counts.contains(key)) {
    return;
  }
  ++it->second;
  m_Parents[key] = parent;
}

GITSKey ReferenceCountService::ReleaseParent(GITSKey key) {
  const std::lock_guard lock(m_Mutex);
  const auto link = m_Parents.find(key);
  if (link == m_Parents.end()) {
    return 0;
  }
  const GITSKey parent = link->second;
  m_Parents.erase(link);
  const auto it = m_Counts.find(parent);
  if (it == m_Counts.end() || --it->second != 0) {
    return 0;
  }
  m_Counts.erase(it);
  return parent;
}

} // namespace gits::opencl
