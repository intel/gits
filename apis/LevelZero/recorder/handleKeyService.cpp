// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "handleKeyService.h"

#include <functional>

namespace gits::levelzero {

HandleKeyService& HandleKeyService::Get() {
  static HandleKeyService* instance = new HandleKeyService();
  return *instance;
}

std::size_t HandleKeyService::TypedHandleHash::operator()(const TypedHandle& handle) const {
  return std::hash<std::type_index>{}(handle.Type) * 31 + std::hash<const void*>{}(handle.Handle);
}

void HandleKeyService::SetKey(std::type_index type, const void* handle, GITSKey key) {
  const std::lock_guard lock(m_Mutex);
  m_Keys.insert_or_assign(TypedHandle{type, handle}, key);
}

GITSKey HandleKeyService::TryGetKey(std::type_index type, const void* handle) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Keys.find(TypedHandle{type, handle});
  return it == m_Keys.end() ? 0 : it->second;
}

GITSKey HandleKeyService::GetOrSetKey(std::type_index type, const void* handle, GITSKey key) {
  const std::lock_guard lock(m_Mutex);
  return m_Keys.try_emplace(TypedHandle{type, handle}, key).first->second;
}

void HandleKeyService::RemoveHandle(std::type_index type, const void* handle, GITSKey key) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Keys.find(TypedHandle{type, handle});
  if (it != m_Keys.end() && it->second == key) {
    m_Keys.erase(it);
  }
}

} // namespace gits::levelzero
