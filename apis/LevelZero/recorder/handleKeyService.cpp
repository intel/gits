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

void UpdateKernelArgumentObject(KernelArgumentValue& arg) {
  arg.Object = KernelArgumentObject::None;
  arg.Key = 0;
  const void* handle = arg.Handle();
  if (handle == nullptr) {
    return;
  }
  auto& keys = HandleKeyService::Get();
  if (const GITSKey imageKey = keys.TryGetKey(typeid(ze_image_handle_t), handle); imageKey != 0) {
    arg.Object = KernelArgumentObject::Image;
    arg.Key = imageKey;
  } else if (const GITSKey samplerKey = keys.TryGetKey(typeid(ze_sampler_handle_t), handle);
             samplerKey != 0) {
    arg.Object = KernelArgumentObject::Sampler;
    arg.Key = samplerKey;
  }
}

} // namespace gits::levelzero
