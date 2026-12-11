// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "hostPtrObjectService.h"

#include <xxhash.h>

#include <algorithm>
#include <utility>

namespace gits::opencl {

HostPtrObjectService& HostPtrObjectService::Get() {
  static HostPtrObjectService* instance = new HostPtrObjectService();
  return *instance;
}

uint64_t HostPtrObjectService::Hash(const void* data, size_t size) {
  return XXH3_64bits(data, size);
}

bool HostPtrObjectService::HasObjects() const {
  return m_Count.load(std::memory_order_relaxed) != 0;
}

void HostPtrObjectService::Created(GITSKey object, uint64_t address, size_t size, uint64_t hash) {
  const std::lock_guard lock(m_Mutex);
  m_Roots[object] = {address, size, hash, false};
  m_Aliases[object] = {object, 0};
  m_Count.store(m_Aliases.size(), std::memory_order_relaxed);
}

void HostPtrObjectService::Derived(GITSKey object, GITSKey parent, uint64_t offset) {
  const std::lock_guard lock(m_Mutex);
  const Alias* alias = FindLocked(parent);
  if (alias == nullptr) {
    return;
  }
  m_Aliases[object] = {alias->Root, alias->Offset + offset};
  m_Count.store(m_Aliases.size(), std::memory_order_relaxed);
}

void HostPtrObjectService::Released(GITSKey object) {
  const std::lock_guard lock(m_Mutex);
  m_Aliases.erase(object);
  m_Roots.erase(object);
  m_Count.store(m_Aliases.size(), std::memory_order_relaxed);
}

std::optional<HostPtrObjectService::Memory> HostPtrObjectService::Find(GITSKey object) {
  const std::lock_guard lock(m_Mutex);
  const Alias* alias = FindLocked(object);
  if (alias == nullptr) {
    return std::nullopt;
  }
  const Root& root = m_Roots.at(alias->Root);
  return Memory{alias->Root, root.Address, root.Size, alias->Offset};
}

void HostPtrObjectService::SetKernelArg(GITSKey kernel, uint32_t index, GITSKey object) {
  const std::lock_guard lock(m_Mutex);
  if (FindLocked(object) != nullptr) {
    m_Kernels[kernel][index] = object;
    return;
  }
  const auto it = m_Kernels.find(kernel);
  if (it != m_Kernels.end()) {
    it->second.erase(index);
  }
}

void HostPtrObjectService::ClearKernelArg(GITSKey kernel, uint32_t index) {
  SetKernelArg(kernel, index, 0);
}

void HostPtrObjectService::CloneKernel(GITSKey kernel, GITSKey clone) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Kernels.find(kernel);
  if (it != m_Kernels.end()) {
    auto args = it->second;
    m_Kernels[clone] = std::move(args);
  }
}

void HostPtrObjectService::RemoveKernel(GITSKey kernel) {
  const std::lock_guard lock(m_Mutex);
  m_Kernels.erase(kernel);
}

std::vector<GITSKey> HostPtrObjectService::KernelObjects(GITSKey kernel) {
  const std::lock_guard lock(m_Mutex);
  std::vector<GITSKey> objects;
  const auto it = m_Kernels.find(kernel);
  if (it == m_Kernels.end()) {
    return objects;
  }
  for (const auto& [index, object] : it->second) {
    if (FindLocked(object) != nullptr &&
        std::find(objects.begin(), objects.end(), object) == objects.end()) {
      objects.push_back(object);
    }
  }
  return objects;
}

std::optional<HostPtrObjectService::Unchecked> HostPtrObjectService::TakeUnchecked(GITSKey object) {
  const std::lock_guard lock(m_Mutex);
  const Alias* alias = FindLocked(object);
  if (alias == nullptr) {
    return std::nullopt;
  }
  Root& root = m_Roots.at(alias->Root);
  if (std::exchange(root.Checked, true)) {
    return std::nullopt;
  }
  return Unchecked{root.Address, root.Size, root.Hash};
}

const HostPtrObjectService::Alias* HostPtrObjectService::FindLocked(GITSKey object) const {
  if (object == 0) {
    return nullptr;
  }
  const auto it = m_Aliases.find(object);
  if (it == m_Aliases.end() || m_Roots.find(it->second.Root) == m_Roots.end()) {
    return nullptr;
  }
  return &it->second;
}

} // namespace gits::opencl
