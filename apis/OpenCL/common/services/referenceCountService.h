// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace gits::opencl {

// Counts the references an application holds to its objects.
//
// OpenCL objects are reference counted: the command that creates an object gives the
// application one reference, clRetain* adds one and clRelease* takes one away. An object
// ceases to exist for the application with its last reference, and no command says of
// itself that it releases the last one. The recorder has to know, because the driver may
// use the handle again for another object after that (see handleMapService.h); the player,
// because it frees the memory it kept for the object then (see hostMemoryService.h).
//
// Only objects whose creation was observed, recorded or replayed, are counted, by their
// keys. How many references the application holds to any other object is not known, so
// such an object is never reported as gone.
//
// A sub-buffer keeps the buffer it was created from, and an image the buffer or image it was
// made of: the driver releases the parent only after them. Each is counted as one reference
// to its parent, from its creation until its own last reference is released.
class ReferenceCountService {
public:
  // Constructed by the first call that asks for it and never destroyed: other threads may
  // still be in a wrapper when the process exits.
  static ReferenceCountService& Get();
  ReferenceCountService(const ReferenceCountService&) = delete;
  ReferenceCountService& operator=(const ReferenceCountService&) = delete;

  // A command created the object `key`: the application holds one reference.
  void Create(GITSKey key);
  // The application retained the object `key`.
  void Retain(GITSKey key);
  // The application released the object `key`. Returns whether that was its last
  // reference.
  bool Release(GITSKey key);
  // Whether the references to the object `key` are counted: its creation was observed and
  // the application still holds a reference to it.
  bool IsCounted(GITSKey key);

  // The object `key`, just created, holds a reference to the object `parent` until the
  // last reference to `key` is released (see ReleaseParent).
  void HoldParent(GITSKey key, GITSKey parent);
  // The last reference to the object `key` was released: releases the reference it held
  // to its parent. Returns the key of the parent if that was the parent's last reference,
  // 0 otherwise.
  GITSKey ReleaseParent(GITSKey key);

private:
  ReferenceCountService() = default;
  ~ReferenceCountService() = default;

  // Release, with m_Mutex held.
  bool ReleaseLocked(GITSKey key);

  std::mutex m_Mutex;
  std::unordered_map<GITSKey, uint32_t> m_Counts;
  std::unordered_map<GITSKey, GITSKey> m_Parents;
};

} // namespace gits::opencl
