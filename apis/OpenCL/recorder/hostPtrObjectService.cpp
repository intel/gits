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

namespace {

uint64_t CeilDivide(uint64_t value, uint64_t divisor) {
  return (value + divisor - 1) / divisor;
}

// The lines of `pitch` bytes, of which there are `count`, that the bytes from `offset` to `end`
// touch, and the bytes from the first one to the last pixel of the last one.
struct Lines {
  size_t First{};
  size_t Count{};
  size_t Size{};
};
std::optional<Lines> TouchedLines(
    uint64_t offset, uint64_t end, size_t pitch, size_t count, size_t lineBytes) {
  if (pitch == 0) {
    return std::nullopt;
  }
  const uint64_t first = offset / pitch;
  const uint64_t last = std::min<uint64_t>(count, CeilDivide(end, pitch));
  if (first >= last || (last - first == 1 && offset - first * pitch >= lineBytes)) {
    return std::nullopt;
  }
  const size_t lines = static_cast<size_t>(last - first);
  return Lines{static_cast<size_t>(first), lines, (lines - 1) * pitch + lineBytes};
}

} // namespace

std::optional<HostImageWrite> CoveringImageWrite(const HostImageLayout& layout,
                                                 uint64_t offset,
                                                 size_t size) {
  const size_t rowBytes = layout.Width * layout.ElementSize;
  if (size == 0 || rowBytes == 0) {
    return std::nullopt;
  }
  const uint64_t end = offset + size;
  HostImageWrite write;
  switch (layout.Type) {
  case CL_MEM_OBJECT_IMAGE1D:
  case CL_MEM_OBJECT_IMAGE1D_BUFFER: {
    const auto pixels =
        TouchedLines(offset, end, layout.ElementSize, layout.Width, layout.ElementSize);
    if (!pixels) {
      return std::nullopt;
    }
    write.Origin = {pixels->First, 0, 0};
    write.Region = {pixels->Count, 1, 1};
    write.Offset = pixels->First * layout.ElementSize;
    write.Size = pixels->Size;
    return write;
  }
  case CL_MEM_OBJECT_IMAGE2D:
  case CL_MEM_OBJECT_IMAGE1D_ARRAY: {
    const bool array = layout.Type == CL_MEM_OBJECT_IMAGE1D_ARRAY;
    const size_t pitch = array ? layout.SlicePitch : layout.RowPitch;
    const auto rows =
        TouchedLines(offset, end, pitch, array ? layout.ArraySize : layout.Height, rowBytes);
    if (!rows) {
      return std::nullopt;
    }
    write.Origin = {0, rows->First, 0};
    write.Region = {layout.Width, rows->Count, 1};
    (array ? write.SlicePitch : write.RowPitch) = pitch;
    write.Offset = rows->First * pitch;
    write.Size = rows->Size;
    return write;
  }
  case CL_MEM_OBJECT_IMAGE2D_ARRAY:
  case CL_MEM_OBJECT_IMAGE3D: {
    const size_t sliceBytes = (layout.Height - 1) * layout.RowPitch + rowBytes;
    const auto slices =
        TouchedLines(offset, end, layout.SlicePitch,
                     layout.Type == CL_MEM_OBJECT_IMAGE3D ? layout.Depth : layout.ArraySize,
                     layout.Height != 0 ? sliceBytes : 0);
    if (!slices) {
      return std::nullopt;
    }
    if (slices->Count > 1) {
      write.Origin = {0, 0, slices->First};
      write.Region = {layout.Width, layout.Height, slices->Count};
      write.RowPitch = layout.RowPitch;
      write.SlicePitch = layout.SlicePitch;
      write.Offset = slices->First * layout.SlicePitch;
      write.Size = slices->Size;
      return write;
    }
    const uint64_t slice = slices->First * layout.SlicePitch;
    const auto rows = TouchedLines(offset - std::min(offset, slice),
                                   std::min<uint64_t>(end - slice, layout.SlicePitch),
                                   layout.RowPitch, layout.Height, rowBytes);
    if (!rows) {
      return std::nullopt;
    }
    write.Origin = {0, rows->First, slices->First};
    write.Region = {layout.Width, rows->Count, 1};
    write.RowPitch = layout.RowPitch;
    write.Offset = slice + rows->First * layout.RowPitch;
    write.Size = rows->Size;
    return write;
  }
  default:
    return std::nullopt;
  }
}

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
  AddRoot(object, {address, size, hash, false, std::nullopt});
}

void HostPtrObjectService::Created(GITSKey object, Followed followed) {
  AddRoot(object, {followed.Address, followed.Size, 0, true, std::move(followed)});
}

void HostPtrObjectService::AddRoot(GITSKey object, Root root) {
  const std::lock_guard lock(m_Mutex);
  m_Roots[object] = std::move(root);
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

std::optional<HostPtrObjectService::Forgotten> HostPtrObjectService::Released(GITSKey object) {
  const std::lock_guard lock(m_Mutex);
  std::optional<Forgotten> forgotten;
  const auto root = m_Roots.find(object);
  if (root != m_Roots.end()) {
    if (root->second.Follow) {
      forgotten = Forgotten{root->second.Follow->Address, root->second.Follow->Allocation};
    }
    m_Roots.erase(root);
  }
  m_Aliases.erase(object);
  m_Count.store(m_Aliases.size(), std::memory_order_relaxed);
  return forgotten;
}

std::optional<HostPtrObjectService::Forgotten> HostPtrObjectService::DeviceIgnoresHostWrites(
    GITSKey object) {
  const std::lock_guard lock(m_Mutex);
  const Alias* alias = FindLocked(object);
  if (alias == nullptr) {
    return std::nullopt;
  }
  Root& root = m_Roots.at(alias->Root);
  if (!root.Follow) {
    return std::nullopt;
  }
  const Forgotten forgotten{root.Follow->Address, root.Follow->Allocation};
  root.Follow.reset();
  return forgotten;
}

std::optional<HostPtrObjectService::Memory> HostPtrObjectService::Find(GITSKey object) {
  const std::lock_guard lock(m_Mutex);
  const Alias* alias = FindLocked(object);
  if (alias == nullptr) {
    return std::nullopt;
  }
  const Root& root = m_Roots.at(alias->Root);
  Memory memory{alias->Root, root.Address, root.Size, alias->Offset};
  if (root.Follow) {
    memory.Followed = true;
    memory.Handle = root.Follow->Handle;
    memory.Image = root.Follow->Image;
  }
  return memory;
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
  if (root.Follow || std::exchange(root.Checked, true)) {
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
