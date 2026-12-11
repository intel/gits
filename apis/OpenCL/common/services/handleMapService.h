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
#include <stdexcept>
#include <string>
#include <unordered_map>

namespace gits::opencl {

// Maps the handles of the objects of an application to the GITSKeys by which a stream
// names them, for the recorder, and the keys to the handles the objects have in the
// player.
//
// A handle is the address of its object, and a driver uses the address again for a later
// object once the first one is gone. The mapping of a handle is therefore removed when its
// object ceases to exist (RemoveHandle), and the handles of every type have a map of
// their own (HandleTypeIndex<T>()): a handle is never taken for an object of another type
// that was at its address before.
//
// A key names one object only, whatever its type, so the keys have one map.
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

  // Gives the object `key` names the handle `handle`.
  template <typename T>
  void SetHandle(GITSKey key, T handle) {
    const std::lock_guard lock(m_Mutex);
    m_KeyToHandle[key] = reinterpret_cast<uint64_t>(handle);
  }

  // Removes the mapping of the object `key` names, both ways, for an object that SetHandle
  // gave a handle. No-op for a key without a handle.
  template <typename T>
  void RemoveKey(GITSKey key) {
    const std::lock_guard lock(m_Mutex);
    const auto it = m_KeyToHandle.find(key);
    if (it == m_KeyToHandle.end()) {
      return;
    }
    RemoveHandleLocked(HandleTypeIndex<T>(), it->second, key);
    m_KeyToHandle.erase(it);
  }

  // Returns the handle of the object `key` names, null for the key 0. Throws for a key
  // that has no handle: no command the player ran returned its object.
  template <typename T>
  T GetHandle(GITSKey key) {
    if (key == 0) {
      return nullptr;
    }
    const std::lock_guard lock(m_Mutex);
    const auto it = m_KeyToHandle.find(key);
    if (it == m_KeyToHandle.end()) {
      throw std::runtime_error("The OpenCL object with the key " + std::to_string(key) +
                               " has no handle: no command returned it.");
    }
    return reinterpret_cast<T>(it->second);
  }

private:
  HandleMapService() = default;
  ~HandleMapService() = default;

  GITSKey TryGetKeyLocked(std::size_t typeIndex, uint64_t handle) const;
  GITSKey GetOrSetKeyLocked(std::size_t typeIndex, uint64_t handle, GITSKey key);
  void RemoveHandleLocked(std::size_t typeIndex, uint64_t handle, GITSKey key);

  std::mutex m_Mutex;
  std::array<std::unordered_map<uint64_t, GITSKey>, HANDLE_TYPE_COUNT> m_ByType;
  std::unordered_map<GITSKey, uint64_t> m_KeyToHandle;
};

} // namespace gits::opencl
