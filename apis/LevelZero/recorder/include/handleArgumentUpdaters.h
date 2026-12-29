// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "captureManager.h"
#include "handleKeyService.h"

#include <cstddef>
#include <typeindex>

// Gives the arguments of a command the keys of the objects they hold, and keeps the
// mapping between handles and keys (HandleKeyService) up to date with the objects of the
// application. The wrappers call these: for the objects a command takes before the driver
// is called, for those it returns after the driver returned.

namespace gits::levelzero {

// Returns the key of an object that exists. An object without a key is one whose creation
// was not observed: a driver or a device, which the driver owns, or the object of a command
// that is not enabled for capture. It gets a key where a stream has it first.
inline GITSKey GetHandleKey(CaptureManager& manager, std::type_index type, const void* handle) {
  if (handle == nullptr) {
    return 0;
  }
  auto& keys = HandleKeyService::Get();
  const GITSKey key = keys.TryGetKey(type, handle);
  return key != 0 ? key : keys.GetOrSetKey(type, handle, manager.CreateHandleKey());
}

// Returns a new key for the object a command created. Replaces the key of an earlier
// object at the address of `handle`.
inline GITSKey RegisterCreatedHandle(CaptureManager& manager,
                                     std::type_index type,
                                     const void* handle) {
  if (handle == nullptr) {
    return 0;
  }
  const GITSKey key = manager.CreateHandleKey();
  HandleKeyService::Get().SetKey(type, handle, key);
  return key;
}

// An object the command takes, or returns without having created it.
template <typename T>
void UpdateHandle(CaptureManager& manager, HandleArgument<T>& arg) {
  arg.Key = GetHandleKey(manager, typeid(T), arg.Value);
}

template <typename T>
void UpdateHandle(CaptureManager& manager, HandleArrayArgument<T>& arg) {
  for (size_t i = 0; i < arg.Value.size(); ++i) {
    arg.Key[i] = GetHandleKey(manager, typeid(T), arg.Value[i]);
  }
}

// An object the command created.
template <typename T>
void UpdateCreatedHandle(CaptureManager& manager, HandleArgument<T>& arg) {
  arg.Key = RegisterCreatedHandle(manager, typeid(T), arg.Value);
}

template <typename T>
void UpdateCreatedHandle(CaptureManager& manager, HandleArrayArgument<T>& arg) {
  for (size_t i = 0; i < arg.Value.size(); ++i) {
    arg.Key[i] = RegisterCreatedHandle(manager, typeid(T), arg.Value[i]);
  }
}

// The object a command destroys. One whose creation was not observed and that no stream
// has yet gets a key for this command only: it would be gone when its mapping is made.
template <typename T>
void UpdateReleasedHandle(CaptureManager& manager, HandleArgument<T>& arg) {
  arg.Key = HandleKeyService::Get().TryGetKey(typeid(T), arg.Value);
  if (arg.Key == 0 && arg.Value != nullptr) {
    arg.Key = manager.CreateHandleKey();
  }
}

// The object of a command that destroyed it: the mapping of its handle is removed, as the
// driver may use the address for a new object. `arg` has its key already.
template <typename T>
void ReleaseHandle(const HandleArgument<T>& arg) {
  HandleKeyService::Get().RemoveHandle(typeid(T), arg.Value, arg.Key);
}

// Gives the objects a structure, an array of structures or a chain holds their keys, as
// UpdateHandle does. They are objects that exist, which the command takes or returns.
class HandleKeyVisitor : public HandleVisitor {
public:
  explicit HandleKeyVisitor(CaptureManager& manager) : m_Manager(manager) {}

  void Visit(std::type_index type, const void* handle, GITSKey& key) override {
    key = GetHandleKey(m_Manager, type, handle);
  }

  void Visit(KernelArgumentValue& arg) override {
    UpdateKernelArgumentObject(arg);
  }

private:
  CaptureManager& m_Manager;
};

template <typename ArgumentT>
void UpdateHandles(CaptureManager& manager, ArgumentT& arg) {
  HandleKeyVisitor visitor(manager);
  VisitHandles(visitor, arg);
}

} // namespace gits::levelzero
