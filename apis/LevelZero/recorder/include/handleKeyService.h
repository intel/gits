// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <cstddef>
#include <mutex>
#include <typeindex>
#include <unordered_map>

namespace gits::levelzero {

// Maps the handles of the objects of an application to the GITSKeys by which a stream
// names them.
//
// A handle is the address of its object, and a driver uses the address again for a later
// object once the first one is destroyed. The mapping of a handle is therefore removed when
// its object is destroyed (RemoveHandle), and the handles of every type are mapped apart: a
// handle is never taken for an object of another type that was at its address before.
// Level Zero counts no references to objects, so an object is destroyed by the command
// that destroys it.
class HandleKeyService {
public:
  // Constructed by the first call that asks for it and never destroyed: other threads may
  // still be in a wrapper when the process exits.
  static HandleKeyService& Get();
  HandleKeyService(const HandleKeyService&) = delete;
  HandleKeyService& operator=(const HandleKeyService&) = delete;

  // Gives `handle` of the handle type `type` the key `key`, in place of the key of an
  // earlier object at its address.
  void SetKey(std::type_index type, const void* handle, GITSKey key);

  // Returns the key of `handle`, or 0 if the handle is not mapped.
  GITSKey TryGetKey(std::type_index type, const void* handle);

  // Returns the key of `handle`, which is `key` from now on if the handle was not mapped.
  // For an object whose creation was not observed: threads that come across it at the
  // same time agree on one key.
  GITSKey GetOrSetKey(std::type_index type, const void* handle, GITSKey key);

  // Removes the mapping of `handle` if its key still is `key`. By the time the command
  // that destroyed an object has returned, the driver may have given the address to a new
  // object, whose mapping has to stay. No-op for a handle that is not mapped.
  void RemoveHandle(std::type_index type, const void* handle, GITSKey key);

private:
  HandleKeyService() = default;
  ~HandleKeyService() = default;

  struct TypedHandle {
    std::type_index Type;
    const void* Handle;
    bool operator==(const TypedHandle& other) const = default;
  };
  struct TypedHandleHash {
    std::size_t operator()(const TypedHandle& handle) const;
  };

  std::mutex m_Mutex;
  std::unordered_map<TypedHandle, GITSKey, TypedHandleHash> m_Keys;
};

// Gives `arg` the image or the sampler whose handle its value is. A kernel argument is an
// object only if its value is the handle of one that has a key: other values of its size
// give no object a key.
void UpdateKernelArgumentObject(KernelArgumentValue& arg);

} // namespace gits::levelzero
