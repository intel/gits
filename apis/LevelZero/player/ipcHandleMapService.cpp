// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "ipcHandleMapService.h"

#include <cstring>
#include <stdexcept>

namespace gits::levelzero {

template <typename Handle>
IpcHandleMapService<Handle>& IpcHandleMapService<Handle>::Get() {
  static IpcHandleMapService instance;
  return instance;
}

template <typename Handle>
void IpcHandleMapService<Handle>::Add(const Handle& recorded, const Handle& replay) {
  m_Handles[BytesOf(recorded)] = replay;
}

template <typename Handle>
void IpcHandleMapService<Handle>::Remove(const Handle& recorded) {
  m_Handles.erase(BytesOf(recorded));
}

template <typename Handle>
const Handle* IpcHandleMapService<Handle>::Find(const Handle& recorded) const {
  const auto it = m_Handles.find(BytesOf(recorded));
  return it != m_Handles.end() ? &it->second : nullptr;
}

template <typename Handle>
typename IpcHandleMapService<Handle>::Bytes IpcHandleMapService<Handle>::BytesOf(
    const Handle& handle) {
  static_assert(sizeof(handle.data) == sizeof(Bytes));
  Bytes bytes{};
  std::memcpy(bytes.data(), handle.data, bytes.size());
  return bytes;
}

template <typename Handle>
void MapIpcHandle(const StructArrayArgument<Handle>& recorded, const Handle* replay) {
  if (recorded.Value.empty() || replay == nullptr) {
    return;
  }
  IpcHandleMapService<Handle>::Get().Add(recorded.Value[0].m_Value, *replay);
}

template <typename Handle>
void UnmapIpcHandle(const Structure<Handle>& recorded) {
  IpcHandleMapService<Handle>::Get().Remove(recorded.m_Value);
}

template <typename Handle>
bool ReplaysIpcHandle(ze_result_t recorded, Handle& handle) {
  if (const Handle* replay = IpcHandleMapService<Handle>::Get().Find(handle)) {
    handle = *replay;
    return true;
  }
  if (recorded == ZE_RESULT_SUCCESS) {
    throw std::runtime_error("The stream uses a Level Zero IPC handle that another process "
                             "shared. GITS can't replay the memory or the events of other "
                             "processes.");
  }
  return false;
}

template class IpcHandleMapService<ze_ipc_mem_handle_t>;
template void MapIpcHandle(const StructArrayArgument<ze_ipc_mem_handle_t>&,
                           const ze_ipc_mem_handle_t*);
template void UnmapIpcHandle(const Structure<ze_ipc_mem_handle_t>&);
template bool ReplaysIpcHandle(ze_result_t, ze_ipc_mem_handle_t&);

template class IpcHandleMapService<ze_ipc_event_pool_handle_t>;
template void MapIpcHandle(const StructArrayArgument<ze_ipc_event_pool_handle_t>&,
                           const ze_ipc_event_pool_handle_t*);
template void UnmapIpcHandle(const Structure<ze_ipc_event_pool_handle_t>&);
template bool ReplaysIpcHandle(ze_result_t, ze_ipc_event_pool_handle_t&);

template class IpcHandleMapService<ze_ipc_event_counter_based_handle_t>;
template void MapIpcHandle(const StructArrayArgument<ze_ipc_event_counter_based_handle_t>&,
                           const ze_ipc_event_counter_based_handle_t*);
template bool ReplaysIpcHandle(ze_result_t, ze_ipc_event_counter_based_handle_t&);

} // namespace gits::levelzero
