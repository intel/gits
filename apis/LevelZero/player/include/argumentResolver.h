// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <typeindex>
#include <vector>

namespace gits::levelzero {

// What turning the arguments of a command back into what the driver takes needs from the
// player: the handle of each object a stream names by its key, the address in this process
// of memory a stream names by its address in the process that recorded it, and memory for
// the structures and arrays the call points to. That memory lives as long as the resolver,
// which outlives the call.
class ArgumentResolver {
public:
  ArgumentResolver() = default;
  ArgumentResolver(const ArgumentResolver&) = delete;
  ArgumentResolver& operator=(const ArgumentResolver&) = delete;
  virtual ~ArgumentResolver() = default;

  // The handle of the object of the handle type `type` whose key is `key`; null for key 0.
  virtual void* ResolveHandle(std::type_index type, GITSKey key) = 0;

  // The address in this process of the memory at `address` in the stream, of which the
  // command uses `size` bytes, or 0 if it does not tell; null for 0.
  virtual void* ResolveAddress(uint64_t address, size_t size) = 0;

  // `value`, which the stream holds where an address may be, as an address in this process if
  // it is an address in memory the player maps, else `value`.
  virtual uint64_t TranslateStoredAddress(uint64_t value) = 0;

  // `count` value-initialized elements. Never null, even for no elements: a pointer to no
  // elements is not a null pointer.
  template <typename T>
  T* Allocate(size_t count) {
    auto storage = std::make_shared<T[]>(std::max<size_t>(count, 1));
    T* elements = storage.get();
    m_Storage.push_back(std::move(storage));
    return elements;
  }

private:
  std::vector<std::shared_ptr<void>> m_Storage;
};

// The structure of a chain `node` holds, as the driver takes it, with the structures
// chained to it. Specialized for each enumeration of structure types
// (replayStructuresAuto.cpp).
template <typename StypeT>
void* ResolveChain(ArgumentResolver& resolver, const ChainNode<StypeT>& node);

} // namespace gits::levelzero
