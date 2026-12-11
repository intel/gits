// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "handleTypeIndexAuto.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace gits::opencl {

// Maps the handles of the objects of an application to the GITSKeys by which a stream
// names them.
//
// A handle is the address of its object, and a driver uses the address again for a later
// object once the first one is gone. The mapping of a handle is therefore removed when its
// object ceases to exist (RemoveHandle), and the handles of every type have a map of
// their own (HandleTypeIndex<T>()): a handle is never taken for an object of another type
// that was at its address before.
class HandleMapService {
public:
  // Constructed by the first call that asks for it and never destroyed: other threads may
  // still be in a wrapper when the process exits.
  static HandleMapService& Get();
  HandleMapService(const HandleMapService&) = delete;
  HandleMapService& operator=(const HandleMapService&) = delete;

  // Gives `handle` the key `key`, in place of the key of an earlier object at its address.
  template <typename T>
  void SetKey(T handle, GITSKey key) {
    const std::lock_guard lock(m_Mutex);
    m_ByType[HandleTypeIndex<T>()][reinterpret_cast<uint64_t>(handle)] = key;
  }

  // Returns the key of `handle`, or 0 if the handle is not mapped.
  template <typename T>
  GITSKey TryGetKey(T handle) {
    const std::lock_guard lock(m_Mutex);
    return TryGetKeyLocked(HandleTypeIndex<T>(), reinterpret_cast<uint64_t>(handle));
  }

  // Returns the key of `handle`, which is `key` from now on if the handle was not mapped.
  // For an object whose creation was not observed: threads that come across it at the
  // same time agree on one key.
  template <typename T>
  GITSKey GetOrSetKey(T handle, GITSKey key) {
    const std::lock_guard lock(m_Mutex);
    return GetOrSetKeyLocked(HandleTypeIndex<T>(), reinterpret_cast<uint64_t>(handle), key);
  }

  // Removes the mapping of `handle` if its key still is `key`. By the time the command
  // that ended an object has returned, the driver may have given the address to a new
  // object, whose mapping has to stay. No-op for a handle that is not mapped.
  template <typename T>
  void RemoveHandle(T handle, GITSKey key) {
    const std::lock_guard lock(m_Mutex);
    RemoveHandleLocked(HandleTypeIndex<T>(), reinterpret_cast<uint64_t>(handle), key);
  }

private:
  HandleMapService() = default;
  ~HandleMapService() = default;

  GITSKey TryGetKeyLocked(std::size_t typeIndex, uint64_t handle) const;
  GITSKey GetOrSetKeyLocked(std::size_t typeIndex, uint64_t handle, GITSKey key);
  void RemoveHandleLocked(std::size_t typeIndex, uint64_t handle, GITSKey key);

  std::mutex m_Mutex;
  std::array<std::unordered_map<uint64_t, GITSKey>, HANDLE_TYPE_COUNT> m_ByType;
};

} // namespace gits::opencl
