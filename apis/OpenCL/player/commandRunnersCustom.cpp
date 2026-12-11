// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// The runners codegen/generator_player.py lists in CUSTOM_RUNNER_COMMANDS. They do what the
// generated runners do (see commandRunnersAuto.cpp) and keep the memory the driver uses
// after the command returned (see hostMemoryService.h), or make the function a lookup of an
// extension function returned the one the commands after it are given to.

#include "commandRunnersAuto.h"

#include "clDispatchAuto.h"
#include "extensionFunctions.h"
#include "imageQuery.h"
#include "layerAuto.h"
#include "log.h"
#include "playerManager.h"
#include "replayArguments.h"

#include <algorithm>
#include <mutex>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gits::opencl {

namespace {

// A blocking read that succeeded has filled the memory when the layers get the command; the
// layers may look at it until the runner returns.
template <typename CommandT>
void ExposeRead(CommandT& command, const std::vector<uint8_t>& memory, cl_bool blocking) {
  if (command.m_Return.Value == CL_SUCCESS && blocking == CL_TRUE && command.m_ptr.Value != 0 &&
      !memory.empty()) {
    command.m_HostMemory = memory.data();
    command.m_HostMemorySize = memory.size();
  }
}

// A buffer or an image created with CL_MEM_USE_HOST_PTR uses the memory it was created with
// for as long as it exists.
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

// Logs `message` followed by `name`, once per distinct text.
void WarnOnce(const char* message, const char* name) {
  static std::mutex warningMutex;
  static std::unordered_set<std::string> alreadyWarned;
  std::string text = std::string(message) + name;
  const std::lock_guard lock(warningMutex);
  if (alreadyWarned.insert(text).second) {
    LOG_WARNING << text;
  }
}

// Makes `function`, which the library returned to the player for the lookup of `name` for
// `platform`, or for no platform in particular if `platform` is null, the function the
// commands after the lookup are given to. `recorded` is the function the application got,
// which the command keeps for the layers, as the stream holds it.
void UseLookedUpFunction(const char* name,
                         void* function,
                         cl_platform_id platform,
                         uint64_t recorded) {
  if (name == nullptr) {
    return;
  }
  if (function == nullptr) {
    if (recorded != 0) {
      WarnOnce("The OpenCL library returns no function for a name the application obtained "
               "one for when the stream was recorded. The commands that call it fail: ",
               name);
    }
    return;
  }
  switch (BindExtensionFunction(name, function, platform)) {
  case ExtensionFunctionBinding::NotACommand:
  case ExtensionFunctionBinding::Bound:
    break;
  case ExtensionFunctionBinding::OtherFunctionInUse:
    WarnOnce("The OpenCL library returned a function other than the one already in use, for "
             "a command that takes no object to tell the two apart by. The commands after "
             "the lookup are given to the one in use: ",
             name);
    break;
  case ExtensionFunctionBinding::DriverUnknown:
    WarnOnce("The OpenCL library returned a function when asked for no platform in "
             "particular, but no platform returns it when asked directly. The commands that "
             "call it fail: ",
             name);
    break;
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

void clCreateBufferWithPropertiesRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_context);
    UpdateHandle(command.m_properties);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    command.m_Return.Value =
        g_DispatchTable.clCreateBufferWithProperties.load(std::memory_order_acquire)(
            command.m_context.Value, InputPointer(command.m_properties), command.m_flags.Value,
            command.m_size.Value, InputPointer(command.m_host_ptr),
            OutputPointer(command.m_errcode_ret, 1));
    UpdateCreatedHandle(command.m_Return);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  KeepHostMemory(manager, command);
}

void clCreateImageRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_context);
    UpdateHandle(command.m_image_desc);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    command.m_Return.Value = g_DispatchTable.clCreateImage.load(std::memory_order_acquire)(
        command.m_context.Value, command.m_flags.Value, InputPointer(command.m_image_format),
        InputPointer(command.m_image_desc), InputPointer(command.m_host_ptr),
        OutputPointer(command.m_errcode_ret, 1));
    UpdateCreatedHandle(command.m_Return);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  KeepHostMemory(manager, command);
}

void clCreateImageWithPropertiesRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_context);
    UpdateHandle(command.m_properties);
    UpdateHandle(command.m_image_desc);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    command.m_Return.Value =
        g_DispatchTable.clCreateImageWithProperties.load(std::memory_order_acquire)(
            command.m_context.Value, InputPointer(command.m_properties), command.m_flags.Value,
            InputPointer(command.m_image_format), InputPointer(command.m_image_desc),
            InputPointer(command.m_host_ptr), OutputPointer(command.m_errcode_ret, 1));
    UpdateCreatedHandle(command.m_Return);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  KeepHostMemory(manager, command);
}

void clCreateImage2DRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_context);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    command.m_Return.Value = g_DispatchTable.clCreateImage2D.load(std::memory_order_acquire)(
        command.m_context.Value, command.m_flags.Value, InputPointer(command.m_image_format),
        command.m_image_width.Value, command.m_image_height.Value, command.m_image_row_pitch.Value,
        InputPointer(command.m_host_ptr), OutputPointer(command.m_errcode_ret, 1));
    UpdateCreatedHandle(command.m_Return);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  KeepHostMemory(manager, command);
}

void clCreateImage3DRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_context);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    command.m_Return.Value = g_DispatchTable.clCreateImage3D.load(std::memory_order_acquire)(
        command.m_context.Value, command.m_flags.Value, InputPointer(command.m_image_format),
        command.m_image_width.Value, command.m_image_height.Value, command.m_image_depth.Value,
        command.m_image_row_pitch.Value, command.m_image_slice_pitch.Value,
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
    ExposeRead(command, memory, command.m_blocking_read.Value);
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

namespace {

// The three coordinates of an origin or a region of the stream, 1 for those it lacks. False if
// the stream holds none.
bool Coordinates(const ArrayArgument<uint64_t>& arg, size_t (&coordinates)[3]) {
  if (!arg.HasValue || arg.Data.size() < 3) {
    return false;
  }
  for (size_t i = 0; i < 3; ++i) {
    coordinates[i] = static_cast<size_t>(arg.Data[i]);
  }
  return true;
}

// The memory a read of a region of an image fills: as many bytes as the region takes. The
// stream holds no size, so the player asks the driver for the size of a pixel, as the recorder
// did. A read of an image the driver does not know gets one byte: the command fails.
std::vector<uint8_t> MemoryOfImageRead(cl_mem image,
                                       const ArrayArgument<uint64_t>& region,
                                       size_t rowPitch,
                                       size_t slicePitch) {
  size_t extent[3]{};
  ImageProperties properties;
  size_t bytes = 0;
  if (Coordinates(region, extent) && QueryImageProperties(image, properties)) {
    bytes =
        ImageEnqueueExtent(properties.ElementSize, properties.Type, extent, rowPitch, slicePitch);
  }
  return std::vector<uint8_t>(std::max<size_t>(bytes, 1));
}

// The pitch a map wrote, or zero if there is none.
size_t PitchOf(const ArrayArgument<uint64_t>& pitch) {
  return pitch.HasValue && !pitch.Data.empty() ? static_cast<size_t>(pitch.Data[0]) : 0;
}

} // namespace

void clEnqueueReadImageRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_image);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  std::vector<uint8_t> memory;
  if (manager.ExecuteCommands()) {
    void* ptr = nullptr;
    if (command.m_ptr.Value != 0) {
      memory = MemoryOfImageRead(command.m_image.Value, command.m_region, command.m_row_pitch.Value,
                                 command.m_slice_pitch.Value);
      ptr = memory.data();
    }
    size_t origin[3]{};
    size_t region[3]{};
    command.m_Return.Value = g_DispatchTable.clEnqueueReadImage.load(std::memory_order_acquire)(
        command.m_command_queue.Value, command.m_image.Value, command.m_blocking_read.Value,
        Coordinates(command.m_origin, origin) ? origin : nullptr,
        Coordinates(command.m_region, region) ? region : nullptr, command.m_row_pitch.Value,
        command.m_slice_pitch.Value, ptr, command.m_num_events_in_wait_list.Value,
        InputPointer(command.m_event_wait_list), OutputHandles(command.m_event, 1));
    if (command.m_Return.Value == CL_SUCCESS) {
      UpdateCreatedHandles("clEnqueueReadImage", command.m_event);
    } else {
      DiscardOutput(command.m_event);
    }
    ExposeRead(command, memory, command.m_blocking_read.Value);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  KeepUntilFinished(manager, command, command.m_blocking_read.Value, memory);
  WaitedIfBlocking(manager, command, command.m_blocking_read.Value);
}

void clEnqueueWriteImageRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_image);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    size_t origin[3]{};
    size_t region[3]{};
    command.m_Return.Value = g_DispatchTable.clEnqueueWriteImage.load(std::memory_order_acquire)(
        command.m_command_queue.Value, command.m_image.Value, command.m_blocking_write.Value,
        Coordinates(command.m_origin, origin) ? origin : nullptr,
        Coordinates(command.m_region, region) ? region : nullptr, command.m_input_row_pitch.Value,
        command.m_input_slice_pitch.Value, InputPointer(command.m_ptr),
        command.m_num_events_in_wait_list.Value, InputPointer(command.m_event_wait_list),
        OutputHandles(command.m_event, 1));
    if (command.m_Return.Value == CL_SUCCESS) {
      UpdateCreatedHandles("clEnqueueWriteImage", command.m_event);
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

void clEnqueueReadBufferRectRunner::Run() {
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
    size_t bufferOrigin[3]{};
    size_t hostOrigin[3]{};
    size_t region[3]{};
    const bool described = Coordinates(command.m_buffer_origin, bufferOrigin) &&
                           Coordinates(command.m_host_origin, hostOrigin) &&
                           Coordinates(command.m_region, region);
    void* ptr = nullptr;
    if (command.m_ptr.Value != 0) {
      const size_t bytes = described
                               ? HostRectBytes(hostOrigin, region, command.m_host_row_pitch.Value,
                                               command.m_host_slice_pitch.Value)
                               : 0;
      memory.resize(std::max<size_t>(bytes, 1));
      ptr = memory.data();
    }
    command.m_Return.Value =
        g_DispatchTable.clEnqueueReadBufferRect.load(std::memory_order_acquire)(
            command.m_command_queue.Value, command.m_buffer.Value, command.m_blocking_read.Value,
            command.m_buffer_origin.HasValue ? bufferOrigin : nullptr,
            command.m_host_origin.HasValue ? hostOrigin : nullptr,
            command.m_region.HasValue ? region : nullptr, command.m_buffer_row_pitch.Value,
            command.m_buffer_slice_pitch.Value, command.m_host_row_pitch.Value,
            command.m_host_slice_pitch.Value, ptr, command.m_num_events_in_wait_list.Value,
            InputPointer(command.m_event_wait_list), OutputHandles(command.m_event, 1));
    if (command.m_Return.Value == CL_SUCCESS) {
      UpdateCreatedHandles("clEnqueueReadBufferRect", command.m_event);
    } else {
      DiscardOutput(command.m_event);
    }
    ExposeRead(command, memory, command.m_blocking_read.Value);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  KeepUntilFinished(manager, command, command.m_blocking_read.Value, memory);
  WaitedIfBlocking(manager, command, command.m_blocking_read.Value);
}

void clEnqueueWriteBufferRectRunner::Run() {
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
    size_t bufferOrigin[3]{};
    size_t hostOrigin[3]{};
    size_t region[3]{};
    Coordinates(command.m_buffer_origin, bufferOrigin);
    Coordinates(command.m_host_origin, hostOrigin);
    Coordinates(command.m_region, region);
    command.m_Return.Value =
        g_DispatchTable.clEnqueueWriteBufferRect.load(std::memory_order_acquire)(
            command.m_command_queue.Value, command.m_buffer.Value, command.m_blocking_write.Value,
            command.m_buffer_origin.HasValue ? bufferOrigin : nullptr,
            command.m_host_origin.HasValue ? hostOrigin : nullptr,
            command.m_region.HasValue ? region : nullptr, command.m_buffer_row_pitch.Value,
            command.m_buffer_slice_pitch.Value, command.m_host_row_pitch.Value,
            command.m_host_slice_pitch.Value, InputPointer(command.m_ptr),
            command.m_num_events_in_wait_list.Value, InputPointer(command.m_event_wait_list),
            OutputHandles(command.m_event, 1));
    if (command.m_Return.Value == CL_SUCCESS) {
      UpdateCreatedHandles("clEnqueueWriteBufferRect", command.m_event);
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
void clEnqueueMapImageRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_image);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    size_t origin[3]{};
    size_t region[3]{};
    MappedRegion mappedRegion;
    mappedRegion.RecordedRowPitch = PitchOf(command.m_image_row_pitch);
    mappedRegion.RecordedSlicePitch = PitchOf(command.m_image_slice_pitch);
    void* mapped = g_DispatchTable.clEnqueueMapImage.load(std::memory_order_acquire)(
        command.m_command_queue.Value, command.m_image.Value, command.m_blocking_map.Value,
        command.m_map_flags.Value, Coordinates(command.m_origin, origin) ? origin : nullptr,
        Coordinates(command.m_region, region) ? region : nullptr,
        OutputPointer(command.m_image_row_pitch, 1), OutputPointer(command.m_image_slice_pitch, 1),
        command.m_num_events_in_wait_list.Value, InputPointer(command.m_event_wait_list),
        OutputHandles(command.m_event, 1), OutputPointer(command.m_errcode_ret, 1));
    if (mapped != nullptr) {
      UpdateCreatedHandles("clEnqueueMapImage", command.m_event);
      mappedRegion.Address = mapped;
      mappedRegion.IsImage = true;
      mappedRegion.RowPitch = PitchOf(command.m_image_row_pitch);
      mappedRegion.SlicePitch = PitchOf(command.m_image_slice_pitch);
      ImageProperties properties;
      if (Coordinates(command.m_region, region) &&
          QueryImageProperties(command.m_image.Value, properties)) {
        const bool array1D = properties.Type == CL_MEM_OBJECT_IMAGE1D_ARRAY;
        mappedRegion.RowBytes = region[0] * properties.ElementSize;
        mappedRegion.Rows = array1D ? 1 : region[1];
        mappedRegion.Slices = array1D ? region[1] : region[2];
      }
      manager.GetHostMemoryService().Mapped(command.m_image.Key, command.m_Return.Value,
                                            mappedRegion);
      if (command.m_blocking_map.Value == CL_TRUE) {
        manager.GetHostMemoryService().Waited();
      }
    } else {
      if (command.m_Return.Value != 0) {
        LOG_WARNING << "clEnqueueMapImage: the map of the object O" << command.m_image.Key
                    << " returned no address in the replay, but succeeded in the stream. The "
                       "commands that unmap the region lose the data written to it.";
      }
      DiscardOutput(command.m_event);
      DiscardOutput(command.m_image_row_pitch);
      DiscardOutput(command.m_image_slice_pitch);
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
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
      manager.GetHostMemoryService().Mapped(command.m_buffer.Key, command.m_Return.Value,
                                            MappedRegion{mapped});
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
    const MappedRegion* region =
        hostMemory.FindMapped(command.m_memobj.Key, command.m_mapped_ptr.Value);
    void* mapped = region != nullptr ? region->Address : nullptr;
    if (mapped == nullptr) {
      LOG_WARNING << "clEnqueueUnmapMemObject: the region of the object O" << command.m_memobj.Key
                  << " that the map of the stream returned " << command.m_mapped_ptr.Value
                  << " for is not mapped in the replay; the driver is given no address"
                  << (command.m_mapped_ptr.HasData ? " and the data written to the region is lost"
                                                   : "")
                  << ".";
    } else if (command.m_mapped_ptr.HasData) {
      CopyToMappedRegion(*region, command.m_mapped_ptr.Data);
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

void clGetExtensionFunctionAddressRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    const char* name = InputPointer(command.m_func_name);
    void* function =
        g_DispatchTable.clGetExtensionFunctionAddress.load(std::memory_order_acquire)(name);
    UseLookedUpFunction(name, function, nullptr, command.m_Return.Value);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

void clGetExtensionFunctionAddressForPlatformRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_platform);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    const char* name = InputPointer(command.m_func_name);
    void* function = g_DispatchTable.clGetExtensionFunctionAddressForPlatform.load(
        std::memory_order_acquire)(command.m_platform.Value, name);
    UseLookedUpFunction(name, function, command.m_platform.Value, command.m_Return.Value);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

} // namespace gits::opencl
