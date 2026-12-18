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
#include "contextProperties.h"
#include "glObjects.h"
#include "handleMapService.h"
#include "hostPtrObjectService.h"
#include "kernelArgKindService.h"
#include "log.h"
#include "programBinaryService.h"
#include "recorderWrappers.h"
#include "referenceCountService.h"
#include "usmMemoryService.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <type_traits>

// Gives the arguments of a command the keys of the objects they hold, and keeps the
// mapping between handles and keys (HandleMapService) up to date with the objects of the
// application. The wrappers call these: for the objects a command takes before the driver
// is called, for those it returns after the driver returned.

namespace gits::opencl {

// Whether the objects of the type T get keys even when the manager maps no handles: the types whose
// keys the recorder reads without a stream and without a layer that reads keys. The check of host
// memory keeps what the driver said about a context by its key (hostMemoryCheck.cpp), and the
// handles a semaphore exported are known by its key (externalHandleCapture.cpp). Such code reads
// keys through AlwaysMappedKey, so that a type missing here does not compile.
template <typename T>
constexpr bool ALWAYS_HAS_KEYS =
    std::is_same_v<T, cl_context> || std::is_same_v<T, cl_semaphore_khr>;

// Whether the objects of the type T get keys. Unless the manager maps handles, only those of the
// types ALWAYS_HAS_KEYS names do. The objects of the other types then keep the key 0, for which
// the services that follow objects by their keys keep nothing.
template <typename T>
bool HasKeys(const CaptureManager& manager) {
  return ALWAYS_HAS_KEYS<T> || manager.MapsHandles();
}

// The key of an object, for code that runs whether or not the manager maps handles; 0 for an
// object without one.
template <typename T>
GITSKey AlwaysMappedKey(T handle) {
  static_assert(ALWAYS_HAS_KEYS<T>,
                "The objects of this type have keys only when the manager maps handles");
  return HandleMapService::Get().TryGetKey(handle);
}

// Returns the key of an object that exists. An object without a key is one whose creation
// was not observed: a platform or a device, which no command creates, or the object of a
// command that is not enabled for capture. It gets a key where a stream has it first.
template <typename T>
GITSKey GetHandleKey(CaptureManager& manager, T handle) {
  if (handle == nullptr || !HasKeys<T>(manager)) {
    return 0;
  }
  auto& handleMap = HandleMapService::Get();
  const GITSKey key = handleMap.TryGetKey(handle);
  return key != 0 ? key : handleMap.GetOrSetKey(handle, manager.CreateHandleKey());
}

// Returns a new key for the object a command created, to which the application holds one
// reference. Replaces the key of an earlier object at the address of `handle`.
template <typename T>
GITSKey RegisterCreatedHandle(CaptureManager& manager, T handle) {
  if (handle == nullptr || !HasKeys<T>(manager)) {
    return 0;
  }
  const GITSKey key = manager.CreateHandleKey();
  HandleMapService::Get().SetKey(handle, key);
  ReferenceCountService::Get().Create(key);
  return key;
}

// An object the command takes, or returns without having created it.
template <typename T>
void UpdateHandle(CaptureManager& manager, HandleArgument<T>& arg) {
  arg.Key = GetHandleKey(manager, arg.Value);
}

template <typename T>
void UpdateHandle(CaptureManager& manager, HandleArrayArgument<T>& arg) {
  for (size_t i = 0; i < arg.Value.size(); ++i) {
    arg.Key[i] = GetHandleKey(manager, arg.Value[i]);
  }
}

// A property that shares an object of another API with a context holds a handle of that API.
// GITS records a WGL context with the OpenGL backend, which gives it a key (see glObjects.h),
// and no other such object: a player could not give it to a driver. Why a stream cannot hold a
// context with `properties`, naming the property; empty if it can.
inline std::string InteropContextRefusal(const cl_context_properties* properties, size_t count) {
  if (const char* property = InteropContextPropertyName(properties, count, GlObjectsRecorded())) {
    return std::string("The application creates an OpenCL context with ") + property +
           ", which shares an object of another API with it. GITS does not record that API.";
  }
  const void* glContext = GlContextOfContextProperties(properties, count);
  if (glContext != nullptr && RecordedGlContextKey(glContext) == 0) {
    return "The application creates an OpenCL context with CL_GL_CONTEXT_KHR, which shares the "
           "objects of an OpenGL context with it, and the OpenGL recorder of GITS did not record "
           "the creation of that OpenGL context. Record the application with the OpenGL "
           "interceptor of GITS as well, from its start.";
  }
  return {};
}

// The platform and the OpenGL context among the properties of a context.
inline void UpdateHandle(CaptureManager& manager, ContextPropertiesArgument& arg) {
  const std::string refusal = InteropContextRefusal(arg.Value.data(), arg.Value.size());
  if (!refusal.empty()) {
    RefuseForStream("the command that creates the context", refusal, GIVEN_TO_LAYERS_AS_USUAL);
  }
  arg.PlatformKey = GetHandleKey(manager, arg.GetPlatform());
  arg.GlContextKey =
      RecordedGlContextKey(GlContextOfContextProperties(arg.Value.data(), arg.Value.size()));
}

// The OpenGL context of `context`, from the properties it was created with, or null.
const void* GlContextOf(cl_context context);

// The name, or the handle of a sync object, of an object of OpenGL as a number.
template <typename T>
uint64_t GlObjectNumber(T value) {
  if constexpr (std::is_pointer_v<T>) {
    return reinterpret_cast<uintptr_t>(value);
  } else {
    return static_cast<uint64_t>(value);
  }
}

// An object of OpenGL that the OpenGL context of `context` shares, of the kind `kind`. One the
// OpenGL recorder did not record keeps the key 0 (see RefuseUnrecordedGlObject).
template <typename T>
void UpdateGlObject(GlObjectArgument<T>& arg, GlObject kind, cl_context context) {
  arg.Key = 0;
  if (arg.Value != T{}) {
    arg.Key = RecordedGlObjectKey(kind, GlContextOf(context), GlObjectNumber(arg.Value));
  }
}

// A command that took the object of OpenGL `arg`, which the OpenGL recorder did not record,
// and `succeeded`: a replay could not give the driver the object, and a stream being recorded
// stops. A command that failed is recorded, and its replay is given no object.
void RefuseUnrecordedGlObject(
    const char* command, const char* name, uint64_t value, GITSKey key, bool succeeded);

template <typename T>
void RefuseUnrecordedGlObject(const char* command,
                              const char* name,
                              const GlObjectArgument<T>& arg,
                              bool succeeded) {
  RefuseUnrecordedGlObject(command, name, GlObjectNumber(arg.Value), arg.Key, succeeded);
}

// The devices among the properties of a memory object or of a semaphore.
template <typename Kind>
void UpdateHandle(CaptureManager& manager, PropertiesArgument<Kind>& arg) {
  arg.DeviceKeys.clear();
  for (const size_t place : arg.DevicePlaces()) {
    arg.DeviceKeys.push_back(
        GetHandleKey(manager, reinterpret_cast<cl_device_id>(arg.Value[place])));
  }
}

// The key of the command that exported the Windows handle `handle`, which the command
// `commandKey` imports, or 0 if no recorded command exported it (see externalHandleService.h).
GITSKey RecordedExportKey(uint64_t handle, uint64_t commandKey);

// The handles among the properties a command imports, each by the key of the command of another
// API that exported it (see RefuseUnexportedHandles).
template <typename Kind>
void UpdateExportKeys(PropertiesArgument<Kind>& arg, uint64_t commandKey) {
  arg.ExportKeys.clear();
  for (const size_t place : arg.HandlePlaces()) {
    const uint64_t handle = static_cast<uint64_t>(arg.Value[place]);
    arg.ExportKeys.push_back(handle != 0 ? RecordedExportKey(handle, commandKey) : 0);
  }
}

// A command that imported, among its properties `name`, a handle that no recorded command
// exported, or one of a kind a stream cannot hold, and `succeeded`: a replay could not give the
// driver the object, and a stream being recorded stops. A command that failed is recorded, and
// its replay is given no handle. `property` is the name of the property of a handle of a kind
// a stream cannot hold, 0 for a handle no recorded command exported.
void RefuseUnexportedHandle(const char* command, const char* name, uint64_t property);

template <typename Kind>
void RefuseUnexportedHandles(const char* command,
                             const char* name,
                             const PropertiesArgument<Kind>& arg,
                             bool succeeded) {
  if (!succeeded) {
    return;
  }
  const std::vector<size_t> handles = arg.HandlePlaces();
  for (size_t i = 0; i < handles.size() && i < arg.ExportKeys.size(); ++i) {
    if (arg.Value[handles[i]] != 0 && arg.ExportKeys[i] == 0) {
      RefuseUnexportedHandle(command, name, 0);
    }
  }
  for (const size_t place : arg.Places(PropertyValue::UnsupportedHandle)) {
    RefuseUnexportedHandle(command, name, static_cast<uint64_t>(arg.Value[place - 1]));
  }
}

// After a command that succeeded exported the Windows handle in `handle` of the type `type` of
// the semaphore `semaphore`: the recorders of other APIs record its imports by the key of the
// command, `commandKey` (see externalHandleService.h).
void RecordExportedHandle(const HandleArgument<cl_semaphore_khr>& semaphore,
                          cl_external_semaphore_handle_type_khr type,
                          const ExportedHandleArgument& handle,
                          uint64_t commandKey);

// The handles a semaphore exported can no longer be imported by its key once it ceased to
// exist for the application.
void ExportedHandlesReleased(GITSKey semaphore);

// The buffer or image an image is made of.
inline void UpdateHandle(CaptureManager& manager, ImageDescArgument& arg) {
  arg.MemObjectKey = GetHandleKey(manager, arg.Value.buffer);
}

// The programs the binaries came from (ProgramBinaryService), each binary for its device.
inline void UpdateHandle(CaptureManager&, ProgramBinariesArgument& arg) {
  arg.SourcePrograms.assign(arg.Value.size(), 0);
  arg.SourceIndices.assign(arg.Value.size(), 0);
  for (size_t i = 0; i < arg.Value.size(); ++i) {
    const std::vector<uint8_t>& binary = arg.Value[i].Data;
    const GITSKey device =
        i < arg.Devices.size() ? HandleMapService::Get().TryGetKey(arg.Devices[i]) : 0;
    if (const auto source =
            ProgramBinaryService::Get().Find(binary.data(), binary.size(), device)) {
      arg.SourcePrograms[i] = source->Program;
      arg.SourceIndices[i] = source->Index;
    }
  }
}

// The object of a clRelease* command. One whose creation was not observed and that no
// stream has yet gets a key for this command only: the recorder cannot tell when such an
// object ceases to exist, so it does not start to map its handle where the application
// gives it up.
template <typename T>
void UpdateReleasedHandle(CaptureManager& manager, HandleArgument<T>& arg) {
  if (!HasKeys<T>(manager)) {
    arg.Key = 0;
    return;
  }
  arg.Key = HandleMapService::Get().TryGetKey(arg.Value);
  if (arg.Key == 0 && arg.Value != nullptr) {
    arg.Key = manager.CreateHandleKey();
  }
}

// An object the command created.
template <typename T>
void UpdateOutputHandle(CaptureManager& manager, HandleArgument<T>& arg) {
  arg.Key = RegisterCreatedHandle(manager, arg.Value);
}

template <typename T>
void UpdateOutputHandle(CaptureManager& manager, HandleArrayArgument<T>& arg) {
  for (size_t i = 0; i < arg.Value.size(); ++i) {
    arg.Key[i] = RegisterCreatedHandle(manager, arg.Value[i]);
  }
}

// The object of a clRetain* command that succeeded: the application holds one more
// reference to it. `arg` has its key already.
template <typename T>
void RetainHandle(const HandleArgument<T>& arg) {
  if (arg.Key != 0) {
    ReferenceCountService::Get().Retain(arg.Key);
  }
}

// The object `arg` the command created holds a reference to the object `parent` (see
// referenceCountService.h). The handle of the parent is kept by its key until the parent
// ceases to exist: that may happen with the last reference to `arg`, which does not name
// the parent.
template <typename T, typename ParentT>
void HoldParent(const HandleArgument<T>& arg, const HandleArgument<ParentT>& parent) {
  if (arg.Key == 0 || parent.Key == 0) {
    return;
  }
  ReferenceCountService::Get().HoldParent(arg.Key, parent.Key);
  HandleMapService::Get().SetHandle(parent.Key, parent.Value);
}

// An image made of a buffer or of another image holds a reference to it, as a sub-buffer does.
inline void HoldParent(const HandleArgument<cl_mem>& image, const ImageDescArgument& desc) {
  if (image.Key == 0 || desc.MemObjectKey == 0) {
    return;
  }
  ReferenceCountService::Get().HoldParent(image.Key, desc.MemObjectKey);
  HandleMapService::Get().SetHandle(desc.MemObjectKey, desc.Value.buffer);
}

// The object of a clRelease* command that succeeded: the application holds one reference
// less. With its last reference the object ceases to exist for the application, and the
// mapping of its handle is removed: the driver may use the address for a new object. So
// is the mapping of a parent the object held the last reference to, and of its parent in
// turn, as an image of a sub-buffer holds the sub-buffer. `arg` has its key already.
// Returns whether that was the last reference.
template <typename T>
bool ReleaseHandle(const HandleArgument<T>& arg) {
  auto& counts = ReferenceCountService::Get();
  if (arg.Key == 0 || !counts.Release(arg.Key)) {
    return false;
  }
  auto& handleMap = HandleMapService::Get();
  handleMap.RemoveHandle(arg.Value, arg.Key);
  handleMap.RemoveKey<T>(arg.Key);
  const auto forget = [](GITSKey key) {
    if constexpr (std::is_same_v<T, cl_mem>) {
      if (const auto forgotten = HostPtrObjectService::Get().Released(key)) {
        UsmMemoryService::Get().Freed(forgotten->Address, forgotten->Allocation);
      }
    }
  };
  forget(arg.Key);
  for (GITSKey parent = counts.ReleaseParent(arg.Key); parent != 0;
       parent = counts.ReleaseParent(parent)) {
    handleMap.RemoveKey<T>(parent);
    forget(parent);
  }
  return true;
}

// What is known about the arguments of a kernel goes with the kernel.
inline bool ReleaseHandle(const HandleArgument<cl_kernel>& arg) {
  if (!ReleaseHandle<cl_kernel>(arg)) {
    return false;
  }
  KernelArgKindService::Get().RemoveKernel(arg.Key);
  UsmMemoryService::Get().RemoveKernel(arg.Key);
  HostPtrObjectService::Get().RemoveKernel(arg.Key);
  return true;
}

inline bool ReleaseHandle(const HandleArgument<cl_semaphore_khr>& arg) {
  if (!ReleaseHandle<cl_semaphore_khr>(arg)) {
    return false;
  }
  ExportedHandlesReleased(arg.Key);
  return true;
}

// The value of an information query that is one handle or an array of them.
template <typename T>
void UpdateInfoQueryHandles(CaptureManager& manager, InfoQueryArgument& arg) {
  if (!arg.HasValue) {
    return;
  }
  arg.ContentType = InfoQueryArgument::Content::Handles;
  arg.Keys.clear();
  for (const T handle : arg.GetElements<T>()) {
    arg.Keys.push_back(GetHandleKey(manager, handle));
  }
}

// The value of an information query that is the list of properties of a context.
inline void UpdateInfoQueryContextProperties(CaptureManager& manager, InfoQueryArgument& arg) {
  if (!arg.HasValue) {
    return;
  }
  arg.ContentType = InfoQueryArgument::Content::ContextProperties;
  arg.Keys.assign(1, GetHandleKey(manager, arg.GetPlatform()));
  const std::vector<cl_context_properties> properties = arg.GetElements<cl_context_properties>();
  if (const void* glContext = GlContextOfContextProperties(properties.data(), properties.size())) {
    arg.Keys.push_back(RecordedGlContextKey(glContext));
  }
}

// The value of an information query that consists of pointers into the memory of the
// application, or of numbers of a type as wide as a pointer: `content` is Pointers, Sizes
// or IntPtrs. What the driver wrote stays data if it is not made of whole elements.
inline void UpdateInfoQueryElements(InfoQueryArgument& arg, InfoQueryArgument::Content content) {
  if (arg.HasValue && arg.Data.size() % sizeof(void*) == 0) {
    arg.ContentType = content;
  }
}

// The number of elements a command wrote to an array that has room for `capacity`, when it
// reports through `written` how many there are to write.
template <typename T>
size_t WrittenCount(size_t capacity, const T* written) {
  return written != nullptr ? std::min(capacity, static_cast<size_t>(*written)) : capacity;
}

} // namespace gits::opencl
