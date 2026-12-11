// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "crossApiObjects.h"

#include <cstdint>

// An OpenCL context created with an OpenGL context shares objects with it (cl_khr_gl_sharing,
// cl_khr_gl_event). The OpenGL backend records the OpenGL context and its objects into the same
// stream and replays them, and a stream holds an object of OpenGL by the key that backend gave
// it. The OpenGL backend resolves the keys and objects for a WGL context through
// stream::CrossApiObjectRegistry while it records or replays; otherwise no object of OpenGL has
// a key.
namespace gits::opencl {

// What kind of object of OpenGL a command takes (codegen/gl_object_metadata.py).
using GlObject = stream::OpenGLObjectKind;

// Whether the OpenGL backend records, or replays, the objects of OpenGL in this process.
inline bool GlObjectsRecorded() {
  return stream::CrossApiObjectRegistry::Get().HasRecordedKeyResolver(
      stream::StreamHeader::Api::API_OPENGL);
}

inline bool GlObjectsReplayed() {
  return stream::CrossApiObjectRegistry::Get().HasReplayedObjectResolver(
      stream::StreamHeader::Api::API_OPENGL);
}

// The key the OpenGL recorder gave the WGL context `glContext`, or 0 if it gave none: it did not
// record the creation of the context.
inline uint64_t RecordedGlContextKey(const void* glContext) {
  return stream::CrossApiObjectRegistry::Get().GetRecordedKey(
      GlObject::Context, 0, reinterpret_cast<uintptr_t>(glContext));
}

// The key the OpenGL recorder gave the object `object` of the kind `kind` in the share group of
// the WGL context `glContext`: a name, or the handle of a sync object. 0 if it gave none.
inline uint64_t RecordedGlObjectKey(GlObject kind, const void* glContext, uint64_t object) {
  return stream::CrossApiObjectRegistry::Get().GetRecordedKey(
      kind, reinterpret_cast<uintptr_t>(glContext), object);
}

// The WGL context the OpenGL player created in the place of the one with the key `key`, or null.
inline void* ReplayedGlContext(uint64_t key) {
  return reinterpret_cast<void*>(static_cast<uintptr_t>(
      stream::CrossApiObjectRegistry::Get().GetReplayedObject(GlObject::Context, key)));
}

// The name, or the handle of a sync object, the OpenGL player gave the object with the key `key`,
// or 0.
inline uint64_t ReplayedGlObject(GlObject kind, uint64_t key) {
  return stream::CrossApiObjectRegistry::Get().GetReplayedObject(kind, key);
}

// The device context of the window of the OpenGL player that stands in for the device context
// `recorded` of the application.
inline void* ReplayedGlDeviceContext(void* recorded) {
  return reinterpret_cast<void*>(
      static_cast<uintptr_t>(stream::CrossApiObjectRegistry::Get().GetReplayedObject(
          GlObject::DeviceContext, reinterpret_cast<uintptr_t>(recorded))));
}

} // namespace gits::opencl
