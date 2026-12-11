// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// The runners codegen/generator_player.py lists in CUSTOM_RUNNER_COMMANDS. They do what the
// generated runners do (see commandRunnersAuto.cpp) and keep the memory the driver uses
// after the command returned (see hostMemoryService.h).

#include "commandRunnersAuto.h"

#include "clDispatchAuto.h"
#include "layerAuto.h"
#include "log.h"
#include "playerManager.h"
#include "replayArguments.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace gits::opencl {

namespace {

// A buffer created with CL_MEM_USE_HOST_PTR uses the memory it was created with for as long
// as it exists.
template <typename CommandT>
void KeepHostMemory(PlayerManager& manager, CommandT& command) {
  if (manager.ExecuteCommands() && command.m_Return.Value != nullptr &&
      (command.m_flags.Value & CL_MEM_USE_HOST_PTR) != 0) {
    manager.GetHostMemoryService().KeepForBuffer(command.m_Return.Key,
                                                 std::move(command.m_host_ptr.Data));
  }
}

// After the runner returned, the driver may still read or fill the memory of a non-blocking
// read or write that succeeded.
template <typename CommandT>
void KeepUntilFinished(PlayerManager& manager,
                       const CommandT& command,
                       cl_bool blocking,
                       std::vector<uint8_t>& memory) {
  if (manager.ExecuteCommands() && command.m_Return.Value == CL_SUCCESS && blocking == CL_FALSE) {
    manager.GetHostMemoryService().KeepUntilFinished(command.m_command_queue.Key,
                                                     std::move(memory));
  }
}

// A blocking command that succeeded is a point at which the application waited.
template <typename CommandT>
void WaitedIfBlocking(PlayerManager& manager, const CommandT& command, cl_bool blocking) {
  if (manager.ExecuteCommands() && command.m_Return.Value == CL_SUCCESS && blocking == CL_TRUE) {
    manager.GetHostMemoryService().Waited();
  }
}

} // namespace

void clCreateBufferRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_context);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    command.m_Return.Value = g_DispatchTable.clCreateBuffer.load(std::memory_order_acquire)(
        command.m_context.Value, command.m_flags.Value, command.m_size.Value,
        InputPointer(command.m_host_ptr), OutputPointer(command.m_errcode_ret, 1));
    UpdateCreatedHandle(command.m_Return);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  KeepHostMemory(manager, command);
}

void clEnqueueReadBufferRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_buffer);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  std::vector<uint8_t> memory;
  if (manager.ExecuteCommands()) {
    void* ptr = nullptr;
    if (command.m_ptr.Value != 0) {
      memory.resize(std::max<size_t>(command.m_size.Value, 1));
      ptr = memory.data();
    }
    command.m_Return.Value = g_DispatchTable.clEnqueueReadBuffer.load(std::memory_order_acquire)(
        command.m_command_queue.Value, command.m_buffer.Value, command.m_blocking_read.Value,
        command.m_offset.Value, command.m_size.Value, ptr, command.m_num_events_in_wait_list.Value,
        InputPointer(command.m_event_wait_list), OutputHandles(command.m_event, 1));
    if (command.m_Return.Value == CL_SUCCESS) {
      UpdateCreatedHandles("clEnqueueReadBuffer", command.m_event);
    } else {
      DiscardOutput(command.m_event);
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  KeepUntilFinished(manager, command, command.m_blocking_read.Value, memory);
  WaitedIfBlocking(manager, command, command.m_blocking_read.Value);
}

void clEnqueueWriteBufferRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_buffer);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    command.m_Return.Value = g_DispatchTable.clEnqueueWriteBuffer.load(std::memory_order_acquire)(
        command.m_command_queue.Value, command.m_buffer.Value, command.m_blocking_write.Value,
        command.m_offset.Value, command.m_size.Value, InputPointer(command.m_ptr),
        command.m_num_events_in_wait_list.Value, InputPointer(command.m_event_wait_list),
        OutputHandles(command.m_event, 1));
    if (command.m_Return.Value == CL_SUCCESS) {
      UpdateCreatedHandles("clEnqueueWriteBuffer", command.m_event);
    } else {
      DiscardOutput(command.m_event);
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  KeepUntilFinished(manager, command, command.m_blocking_write.Value, command.m_ptr.Data);
  WaitedIfBlocking(manager, command, command.m_blocking_write.Value);
}

// The command keeps the address the map of the stream returned, which the unmap of the
// stream names; the driver's address is kept by HostMemoryService.
void clEnqueueMapBufferRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_buffer);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    void* mapped = g_DispatchTable.clEnqueueMapBuffer.load(std::memory_order_acquire)(
        command.m_command_queue.Value, command.m_buffer.Value, command.m_blocking_map.Value,
        command.m_map_flags.Value, command.m_offset.Value, command.m_size.Value,
        command.m_num_events_in_wait_list.Value, InputPointer(command.m_event_wait_list),
        OutputHandles(command.m_event, 1), OutputPointer(command.m_errcode_ret, 1));
    if (mapped != nullptr) {
      UpdateCreatedHandles("clEnqueueMapBuffer", command.m_event);
      manager.GetHostMemoryService().Mapped(command.m_buffer.Key, command.m_Return.Value, mapped);
      if (command.m_blocking_map.Value == CL_TRUE) {
        manager.GetHostMemoryService().Waited();
      }
    } else {
      if (command.m_Return.Value != 0) {
        LOG_WARNING << "clEnqueueMapBuffer: the map of the object O" << command.m_buffer.Key
                    << " returned no address in the replay, but succeeded in the stream. The "
                       "commands that unmap the region lose the data written to it.";
      }
      DiscardOutput(command.m_event);
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

void clEnqueueUnmapMemObjectRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_memobj);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    auto& hostMemory = manager.GetHostMemoryService();
    void* mapped = hostMemory.FindMapped(command.m_memobj.Key, command.m_mapped_ptr.Value);
    if (mapped == nullptr) {
      LOG_WARNING << "clEnqueueUnmapMemObject: the region of the object O" << command.m_memobj.Key
                  << " that the map of the stream returned " << command.m_mapped_ptr.Value
                  << " for is not mapped in the replay; the driver is given no address"
                  << (command.m_mapped_ptr.HasData ? " and the data written to the region is lost"
                                                   : "")
                  << ".";
    } else if (command.m_mapped_ptr.HasData) {
      std::copy(command.m_mapped_ptr.Data.begin(), command.m_mapped_ptr.Data.end(),
                static_cast<uint8_t*>(mapped));
    }
    command.m_Return.Value =
        g_DispatchTable.clEnqueueUnmapMemObject.load(std::memory_order_acquire)(
            command.m_command_queue.Value, command.m_memobj.Value, mapped,
            command.m_num_events_in_wait_list.Value, InputPointer(command.m_event_wait_list),
            OutputHandles(command.m_event, 1));
    if (command.m_Return.Value == CL_SUCCESS) {
      UpdateCreatedHandles("clEnqueueUnmapMemObject", command.m_event);
      hostMemory.Unmapped(command.m_memobj.Key, command.m_mapped_ptr.Value);
    } else {
      DiscardOutput(command.m_event);
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

void clFinishRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    command.m_Return.Value =
        g_DispatchTable.clFinish.load(std::memory_order_acquire)(command.m_command_queue.Value);
    if (command.m_Return.Value == CL_SUCCESS) {
      manager.GetHostMemoryService().Finished(command.m_command_queue.Key);
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

void clWaitForEventsRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_event_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    command.m_Return.Value = g_DispatchTable.clWaitForEvents.load(std::memory_order_acquire)(
        command.m_num_events.Value, InputPointer(command.m_event_list));
    if (command.m_Return.Value == CL_SUCCESS) {
      manager.GetHostMemoryService().Waited();
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

} // namespace gits::opencl
