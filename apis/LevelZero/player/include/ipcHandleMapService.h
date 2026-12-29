// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "structuresAuto.h"

#include <ze_api.h>

#include <array>
#include <map>

namespace gits::levelzero {

// The IPC handles the stream got for its memory (zeMemGetIpcHandle), its event pools
// (zeEventPoolGetIpcHandle) or its counter-based events (zeEventCounterBasedGetIpcHandle), by
// their bytes, with those the player got for the same object. `Handle` is the type of the
// handles of one of those kinds, which have a service each, as handles of several kinds may
// have the same bytes. The bytes of a handle mean nothing outside the process that got it. A
// handle the stream did not get was shared by another process, whose memory and events the
// player does not have. The player runs the commands of a stream one after another on one
// thread, so the service takes no lock.
template <typename Handle>
class IpcHandleMapService {
public:
  static IpcHandleMapService& Get();
  IpcHandleMapService(const IpcHandleMapService&) = delete;
  IpcHandleMapService& operator=(const IpcHandleMapService&) = delete;

  void Add(const Handle& recorded, const Handle& replay);
  void Remove(const Handle& recorded);

  // The handle the player got for the object of the handle `recorded`, or null.
  const Handle* Find(const Handle& recorded) const;

private:
  using Bytes = std::array<char, ZE_MAX_IPC_HANDLE_SIZE>;

  IpcHandleMapService() = default;
  ~IpcHandleMapService() = default;

  static Bytes BytesOf(const Handle& handle);

  std::map<Bytes, Handle> m_Handles;
};

// The handle `replay` the driver wrote for the object of which the stream holds the handle
// `recorded`.
template <typename Handle>
void MapIpcHandle(const StructArrayArgument<Handle>& recorded, const Handle* replay);

template <typename Handle>
void UnmapIpcHandle(const Structure<Handle>& recorded);

// Whether the player gives the driver a command that takes the handle `handle` of the stream,
// which becomes the handle the player got for the same object. A command that takes a handle
// another process shared keeps the result `recorded` the stream holds if it failed, and throws
// if it succeeded.
template <typename Handle>
bool ReplaysIpcHandle(ze_result_t recorded, Handle& handle);

} // namespace gits::levelzero
