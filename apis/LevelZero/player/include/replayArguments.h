// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "argumentResolver.h"
#include "replayStructuresAuto.h"

#include <cstddef>
#include <type_traits>

// Turns structures and their chains, as a stream holds them, back into what the driver
// takes. The generated ResolveStructure of each structure (replayStructuresAuto.cpp) fills
// each of its members with ResolveMember, chosen by the type of the member and the class of
// its argument. Pointers point to copies in the memory of the resolver, which the driver
// may write through, so what a command object holds is left as it was.

namespace gits::levelzero {

// The structures `arg` holds, or null.
template <typename T>
T* Resolve(ArgumentResolver& resolver, const StructArrayArgument<T>& arg) {
  if (!arg.HasValue) {
    return nullptr;
  }
  T* structures = resolver.Allocate<T>(arg.Value.size());
  for (size_t i = 0; i < arg.Value.size(); ++i) {
    ResolveStructure(resolver, arg.Value[i], structures[i]);
  }
  return structures;
}

// The structures chained through a pNext, or null.
template <typename StypeT>
void* Resolve(ArgumentResolver& resolver, const ChainArgument<StypeT>& arg) {
  return arg.Next ? ResolveChain(resolver, *arg.Next) : nullptr;
}

template <typename T, typename U>
void ResolveMember(ArgumentResolver& /*resolver*/, T& member, const Argument<U>& arg) {
  member = static_cast<T>(arg.Value);
}

template <typename T>
void ResolveMember(ArgumentResolver& resolver, T& member, const HandleArgument<T>& arg) {
  member = static_cast<T>(resolver.ResolveHandle(typeid(T), arg.Key));
}

template <typename T>
void ResolveMember(ArgumentResolver& resolver, T& member, const Structure<T>& arg) {
  ResolveStructure(resolver, arg, member);
}

// A member array.
template <typename T, typename U, size_t N>
void ResolveMember(ArgumentResolver& /*resolver*/, T (&member)[N], const ArrayArgument<U>& arg) {
  const size_t count = std::min(N, arg.Data.size());
  for (size_t i = 0; i < count; ++i) {
    member[i] = static_cast<T>(arg.Data[i]);
  }
}

template <typename T, size_t N>
void ResolveMember(ArgumentResolver& resolver, T (&member)[N], const StructArrayArgument<T>& arg) {
  const size_t count = std::min(N, arg.Value.size());
  for (size_t i = 0; i < count; ++i) {
    ResolveStructure(resolver, arg.Value[i], member[i]);
  }
}

// A pointer to numbers or to text.
template <typename T, typename U>
void ResolveMember(ArgumentResolver& resolver, T*& member, const ArrayArgument<U>& arg) {
  if (!arg.HasValue) {
    member = nullptr;
    return;
  }
  using Element = std::remove_const_t<T>;
  Element* elements = resolver.Allocate<Element>(arg.Data.size());
  for (size_t i = 0; i < arg.Data.size(); ++i) {
    elements[i] = static_cast<Element>(arg.Data[i]);
  }
  member = elements;
}

// A pointer to bytes.
inline void ResolveMember(ArgumentResolver& resolver,
                          const void*& member,
                          const ArrayArgument<uint8_t>& arg) {
  const uint8_t* bytes = nullptr;
  ResolveMember(resolver, bytes, arg);
  member = bytes;
}

template <typename T>
void ResolveMember(ArgumentResolver& resolver, T*& member, const StructArrayArgument<T>& arg) {
  member = Resolve(resolver, arg);
}

template <typename T>
void ResolveMember(ArgumentResolver& resolver,
                   const T*& member,
                   const StructArrayArgument<T>& arg) {
  member = Resolve(resolver, arg);
}

template <typename T>
void ResolveMember(ArgumentResolver& resolver, T*& member, const MemoryArgument& arg) {
  member = static_cast<T*>(resolver.ResolveAddress(arg.Value));
}

template <typename T, typename StypeT>
void ResolveMember(ArgumentResolver& resolver, T*& member, const ChainArgument<StypeT>& arg) {
  member = Resolve(resolver, arg);
}

inline void ResolveMember(ArgumentResolver& resolver,
                          const ze_module_constants_t*& member,
                          const ModuleConstantsArgument& arg) {
  if (!arg.HasValue) {
    member = nullptr;
    return;
  }
  const size_t count = arg.Ids.size();
  auto* constants = resolver.Allocate<ze_module_constants_t>(1);
  auto* ids = resolver.Allocate<uint32_t>(count);
  auto* values = resolver.Allocate<const void*>(count);
  for (size_t i = 0; i < count; ++i) {
    ids[i] = arg.Ids[i];
    values[i] = arg.Values[i].Data.data();
  }
  constants->numConstants = static_cast<uint32_t>(count);
  constants->pConstantIds = ids;
  constants->pConstantValues = values;
  member = constants;
}

} // namespace gits::levelzero
