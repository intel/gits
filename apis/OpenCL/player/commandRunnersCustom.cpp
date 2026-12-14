// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// The runners codegen/generator_player.py lists in CUSTOM_RUNNER_COMMANDS. They do what the
// generated runners do (see commandRunnersAuto.cpp) and keep the memory the driver uses
// after the command returned (see hostMemoryService.h), give a read, write, copy or map the
// application called blocking to the driver (see Deferred) and to the Post of the layers
// where the call returned (see blockingCallService.h), make the function a lookup of an
// extension function returned the one the commands after it are given to, or keep the shared
// virtual memory and the unified shared memory the driver allocated (see svmService.h). Of what
// the stream holds an unmap, a fill, a copy or a write to a buffer that uses such memory writes to
// it, the addresses in such memory are those of the replay.

#include "commandRunnersAuto.h"

#include "clDispatchAuto.h"
#include "extensionFunctions.h"
#include "imageQuery.h"
#include "layerAuto.h"
#include "log.h"
#include "playerManager.h"
#include "replayArguments.h"
#include "svmService.h"

#include <algorithm>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <sstream>
#include <string>
#include <type_traits>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gits::opencl {

namespace {

// A buffer or an image created with CL_MEM_USE_HOST_PTR uses the memory it was created with
// for as long as it exists.
void KeepHostMemory(PlayerManager& manager,
                    cl_mem memObject,
                    cl_mem_flags flags,
                    SvmOrHostPointerArgument& hostPtr) {
  if (manager.ExecuteCommands() && memObject != nullptr && (flags & CL_MEM_USE_HOST_PTR) != 0) {
    manager.GetHostMemoryService().KeepForMemObject(memObject, std::move(hostPtr.Data));
  }
}

template <typename CommandT>
void KeepHostMemory(PlayerManager& manager, CommandT& command) {
  KeepHostMemory(manager, command.m_Return.Value, command.m_flags.Value, command.m_host_ptr);
}

// The flags of a memory object clCreateBufferWithPropertiesINTEL or
// clCreateImageWithPropertiesINTEL created, as `command` holds them.
template <typename CommandT>
cl_mem_flags MemFlagsOf(const CommandT& command) {
  const auto& properties = command.m_properties.Value;
  return IntelMemFlags(command.m_flags.Value, properties.data(), properties.size());
}

// The number of sub-devices clCreateSubDevices or clCreateSubDevicesEXT created or counted, as
// the command holds it: the count it wrote, or else the devices it wrote, by their keys before
// the replay (`replayed` false) and by the devices of the replay after it.
std::optional<uint64_t> SubDeviceCount(const ArrayArgument<cl_uint>& count,
                                       const HandleArrayArgument<cl_device_id>& devices,
                                       bool replayed) {
  if (count.HasValue && !count.Data.empty()) {
    return count.Data[0];
  }
  if (!devices.HasValue) {
    return std::nullopt;
  }
  if (replayed) {
    return static_cast<uint64_t>(
        std::count_if(devices.Value.begin(), devices.Value.end(),
                      [](cl_device_id device) { return device != nullptr; }));
  }
  return static_cast<uint64_t>(
      std::count_if(devices.Key.begin(), devices.Key.end(), [](GITSKey key) { return key != 0; }));
}

// The partition `properties` asked for and what the device of the replay `device` supports of
// partitioning, as the query `typesQuery` gives the partition types, for an error.
template <typename Kind>
std::string DescribePartitioning(const PartitionPropertiesArgument<Kind>& properties,
                                 cl_device_id device,
                                 cl_device_info typesQuery) {
  const auto getDeviceInfo = g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire);
  std::vector<typename Kind::Type> types;
  size_t size = 0;
  if (getDeviceInfo(device, typesQuery, 0, nullptr, &size) == CL_SUCCESS) {
    types.resize(size / sizeof(typename Kind::Type));
    if (!types.empty() &&
        getDeviceInfo(device, typesQuery, size, types.data(), nullptr) != CL_SUCCESS) {
      types.clear();
    }
  }
  cl_uint maxSubDevices = 0;
  getDeviceInfo(device, CL_DEVICE_PARTITION_MAX_SUB_DEVICES, sizeof(maxSubDevices), &maxSubDevices,
                nullptr);
  std::ostringstream text;
  text << std::hex << "The stream asks for the partition {";
  for (size_t i = 0; i < properties.Value.size(); ++i) {
    text << (i == 0 ? "" : ", ") << "0x" << properties.Value[i];
  }
  text << "}; the device of the replay supports the partition types {";
  bool first = true;
  for (const typename Kind::Type type : types) {
    if (type != 0) {
      text << (first ? "" : ", ") << "0x" << type;
      first = false;
    }
  }
  text << std::dec << "} and at most " << maxSubDevices << " sub-devices.";
  return text.str();
}

// The blocking argument the driver is given for a command the application called with
// `recorded`: a blocking call is enqueued without blocking, but where the next command of the
// stream is the BlockingCallReturnedCommand of the call (see blockingCallService.h). A call is
// blocking with any value other than CL_FALSE, as the recorder and the drivers take it.
cl_bool NonBlocking(cl_bool recorded) {
  if (recorded == CL_FALSE) {
    return CL_FALSE;
  }
  return PlayerManager::Get().GetBlockingCallService().LaunchingBlocking() ? CL_TRUE : CL_FALSE;
}

// Zeroes the pages of the `size` bytes at `memory` that are not zero, as the recorder takes the
// pages of a new allocation of host, shared or fine-grained memory for zero pages (see
// usmMemoryService.h). Memory the driver zeroed is only read, so it is not written again.
void ZeroPages(void* memory, size_t size) {
  constexpr size_t PAGE_SIZE = 4096;
  static const uint8_t zeros[PAGE_SIZE]{};
  auto* bytes = static_cast<uint8_t*>(memory);
  for (size_t offset = 0; offset < size; offset += PAGE_SIZE) {
    const size_t pageBytes = std::min(PAGE_SIZE, size - offset);
    if (std::memcmp(bytes + offset, zeros, pageBytes) != 0) {
      std::memset(bytes + offset, 0, pageBytes);
    }
  }
}

// The runner of a command whose launch was deferred: it holds the command it is given.
template <typename RunnerT, typename CommandT>
class DeferredRunner : public RunnerT {
public:
  explicit DeferredRunner(CommandT&& deferred) {
    this->command = std::move(deferred);
  }
};

// Whether the runner given leaves `command`, which the application called with `blocking`, to
// the BlockingCallService to launch before the next command of the stream runs, when a runner
// of the same type runs it. A call is deferred if it is blocking and the replay gives it to a
// driver.
template <typename RunnerT, typename CommandT>
bool Deferred(const RunnerT&, CommandT& command, cl_bool blocking) {
  auto& manager = PlayerManager::Get();
  auto& service = manager.GetBlockingCallService();
  if (!manager.ExecuteCommands() || blocking == CL_FALSE || service.Launching()) {
    return false;
  }
  const BlockingCallService::Call call{command.m_ThreadId, command.m_Key};
  auto deferred = std::make_shared<DeferredRunner<RunnerT, CommandT>>(std::move(command));
  service.Defer(call, [deferred] { deferred->Run(); });
  return true;
}

// The event the driver is given for a command the application called with `blocking`: the one
// the application asked for, if it did, or else, for a blocking call, `own`, which the player
// waits for where the call returned.
cl_event* EventOf(HandleArrayArgument<cl_event>& event, cl_bool blocking, cl_event& own) {
  return event.HasValue || blocking == CL_FALSE ? OutputHandles(event, 1) : &own;
}

// The event an enqueue that returned `result` wrote, which `command` names.
void UpdateEnqueuedEvent(const char* command, cl_int result, HandleArrayArgument<cl_event>& event) {
  if (result == CL_SUCCESS) {
    UpdateCreatedHandles(command, event);
  } else {
    DiscardOutput(event);
  }
}

// What a runner gave the driver with an enqueue, besides the arguments its command holds.
struct EnqueuedMemory {
  // Memory of the player of `size` bytes, at least one, for the memory of the host the command
  // fills, all of which the layers see once a blocking call completed.
  void* FillHost(size_t size) {
    Filled.resize(std::max<size_t>(size, 1));
    Exposed = Filled.size();
    return Filled.data();
  }

  // The memory of the host the command fills, of which the layers see `Exposed` bytes once a
  // blocking call completed (Command::m_HostMemory).
  std::vector<uint8_t> Filled;
  std::optional<size_t> Exposed;
  // The memory of the host the command reads, which the command holds, if any.
  std::vector<uint8_t>* Read{};
  // The region a map for reading returned, of which the layers see `MappedSize` bytes once a
  // blocking call completed, or at once for a call that did not block (Command::m_HostMemory).
  const void* Mapped{};
  uint64_t MappedSize{};
};

// Gives `command`, an enqueue the runner gave to the driver without blocking, to the Post of the
// layers. The application called it with `blocking`; the driver returned `succeeded`, and
// `own` if the runner gave it the event (EventOf).
//
// For a call that did not block, the layers get the command at once; the driver may still read
// or fill the memory afterwards, which is kept until the queue finished. For a blocking call the
// layers get it where the call returned, after the command completed (see
// blockingCallService.h), which is a point at which the application waited.
template <typename CommandT>
void PostEnqueue(PlayerManager& manager,
                 CommandT& command,
                 cl_bool blocking,
                 bool succeeded,
                 cl_event own,
                 EnqueuedMemory memory = {}) {
  const bool executed = manager.ExecuteCommands() && succeeded;
  if (blocking == CL_FALSE) {
    if (memory.Mapped != nullptr) {
      command.m_HostMemory = memory.Mapped;
      command.m_HostMemorySize = memory.MappedSize;
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    for (std::vector<uint8_t>* kept : {&memory.Filled, memory.Read}) {
      if (executed && kept != nullptr && !kept->empty()) {
        manager.GetHostMemoryService().KeepUntilFinished(
            command.m_command_queue.Key, command.m_command_queue.Value, std::move(*kept));
      }
    }
    return;
  }
  cl_event event = nullptr;
  if (executed) {
    event =
        command.m_event.HasValue && !command.m_event.Value.empty() ? command.m_event.Value[0] : own;
  }
  struct Call {
    CommandT Command;
    std::vector<uint8_t> Filled;
  };
  // Moving a vector keeps the address of its elements, which the driver was given.
  auto call = std::make_shared<Call>(Call{std::move(command), std::move(memory.Filled)});
  const std::optional<size_t> exposed = memory.Exposed;
  auto finish = [call, exposed, mapped = memory.Mapped,
                 mappedSize = memory.MappedSize](bool completed) {
    auto& manager = PlayerManager::Get();
    if (completed) {
      if (exposed && !call->Filled.empty()) {
        call->Command.m_HostMemory = call->Filled.data();
        call->Command.m_HostMemorySize = *exposed;
      } else if (mapped != nullptr) {
        call->Command.m_HostMemory = mapped;
        call->Command.m_HostMemorySize = mappedSize;
      }
      manager.GetHostMemoryService().Waited();
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(call->Command);
    }
  };
  cl_int* returned = nullptr;
  if constexpr (std::is_same_v<decltype(call->Command.m_Return.Value), cl_int>) {
    returned = &call->Command.m_Return.Value;
  } else if (call->Command.m_errcode_ret.HasValue && !call->Command.m_errcode_ret.Data.empty()) {
    returned = &call->Command.m_errcode_ret.Data[0];
  }
  manager.GetBlockingCallService().Called(call->Command.GetName(), call->Command.m_ThreadId,
                                          call->Command.m_Key, event, own != nullptr,
                                          std::move(finish), returned);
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

// Warns, once per command, that `command`, which frees shared virtual memory, is given an
// address that the replay does not free.
void WarnUnknownSvmFree(const char* command) {
  const std::string message =
      std::string(command) +
      " is given an address in no shared virtual memory that clSVMAlloc allocated in the "
      "stream, such as memory allocated before the recording started; "
      "the replay does not free it.";
  WarnOnce(message.c_str());
}

// As WarnUnknownSvmFree, for `command`, which frees unified shared memory.
void WarnUnknownUsmFree(const char* command) {
  const std::string message = std::string(command) +
                              " is given an address in no unified shared memory that "
                              "clDeviceMemAllocINTEL, clHostMemAllocINTEL or "
                              "clSharedMemAllocINTEL allocated in the stream; the replay does "
                              "not free it.";
  WarnOnce(message.c_str());
}

// The shared virtual memory that clEnqueueSVMFree, given a callback, left to the application
// to free, by the address of the stream, with the event of the command in the replay. The
// application freed it in the callback, after the commands before the free completed; the
// commands of the callback are in the stream, but the callback of the replay does nothing. So
// that the clSVMFree of the stream does not free memory those commands still use, it waits
// for the event.
class CallbackFrees {
public:
  void Queued(uint64_t recorded, cl_event event) {
    g_DispatchTable.clRetainEvent.load(std::memory_order_acquire)(event);
    std::lock_guard lock(m_Mutex);
    if (const cl_event earlier = std::exchange(m_Events[recorded], event)) {
      g_DispatchTable.clReleaseEvent.load(std::memory_order_acquire)(earlier);
    }
  }

  void WaitBeforeFree(uint64_t recorded) {
    cl_event event = nullptr;
    {
      std::lock_guard lock(m_Mutex);
      const auto it = m_Events.find(recorded);
      if (it == m_Events.end()) {
        return;
      }
      event = it->second;
      m_Events.erase(it);
    }
    g_DispatchTable.clWaitForEvents.load(std::memory_order_acquire)(1, &event);
    g_DispatchTable.clReleaseEvent.load(std::memory_order_acquire)(event);
  }

private:
  std::mutex m_Mutex;
  std::unordered_map<uint64_t, cl_event> m_Events;
};

CallbackFrees& GetCallbackFrees() {
  static CallbackFrees frees;
  return frees;
}

// Warns that the map `command` of the object `memObject` returned no address in the replay, if
// it returned one when the stream was recorded (`recorded`).
void WarnMapFailed(const char* command, GITSKey memObject, uint64_t recorded) {
  if (recorded != 0) {
    LOG_WARNING << command << ": the map of the object O" << memObject
                << " returned no address in the replay, but succeeded in the stream. The "
                   "commands that unmap the region lose the data written to it.";
  }
}

// After `command`, an allocation `name`, allocated `allocated` in the replay: the memory the
// stream names, `command.m_Return`, is that memory (see SvmService). Memory the application did
// not get when it was recorded is freed again with `freeMemory`. Memory the recorder takes for
// zero pages is zeroed if `zero` (ZeroPages).
template <typename CommandT, typename FreeMemory>
void KeepAllocated(
    const char* name, CommandT& command, void* allocated, bool zero, FreeMemory freeMemory) {
  if (command.m_Return.Value == 0) {
    if (allocated != nullptr) {
      freeMemory(command.m_context.Value, allocated);
    }
  } else if (allocated != nullptr) {
    if (zero) {
      ZeroPages(allocated, static_cast<size_t>(command.m_size.Value));
    }
    SvmService::Get().Allocated(command.m_Return.Value, command.m_size.Value, allocated);
  } else {
    LOG_WARNING << name << " allocated no memory in the replay, but " << command.m_size.Value
                << " bytes when it was recorded. The commands that use the memory fail.";
  }
}

// The memory of the replay that `buffer` uses, if the buffer was created with
// CL_MEM_USE_HOST_PTR; null otherwise, and if no shared virtual or unified shared memory is kept,
// which is the only memory whose addresses the data written to a buffer gets.
uint8_t* BufferStorage(cl_mem buffer) {
  if (buffer == nullptr || !SvmService::Get().HasAllocations()) {
    return nullptr;
  }
  void* storage = nullptr;
  if (g_DispatchTable.clGetMemObjectInfo.load(std::memory_order_acquire)(
          buffer, CL_MEM_HOST_PTR, sizeof(storage), &storage, nullptr) != CL_SUCCESS) {
    return nullptr;
  }
  return static_cast<uint8_t*>(storage);
}

} // namespace

namespace {

// Calls `create`, clCreateSubDevices or clCreateSubDevicesEXT, with `command`, whose number of
// entries is `entries` and whose count of sub-devices is `count`, and stops if the device of the
// replay is not partitioned as the device of the stream was; `typesQuery` gives the partition
// types the device supports.
template <typename CommandT, typename CreateFn>
void ReplaySubDevices(CommandT& command,
                      const Argument<cl_uint>& entries,
                      ArrayArgument<cl_uint>& count,
                      CreateFn create,
                      cl_device_info typesQuery) {
  const cl_int recordedResult = command.m_Return.Value;
  const std::optional<uint64_t> recordedCount = SubDeviceCount(count, command.m_out_devices, false);
  command.m_Return.Value =
      create(command.m_in_device.Value, InputPointer(command.m_properties), entries.Value,
             OutputHandles(command.m_out_devices, entries.Value), OutputPointer(count, 1));
  const std::string mismatch =
      SubDevicesMismatch(recordedResult, recordedCount, command.m_Return.Value,
                         SubDeviceCount(count, command.m_out_devices, true));
  if (!mismatch.empty()) {
    throw std::runtime_error(
        std::string(command.GetName()) + ": " + mismatch + " " +
        DescribePartitioning(command.m_properties, command.m_in_device.Value, typesQuery) +
        " The commands of the stream use the sub-devices it created; replay the stream on a "
        "device that can be partitioned in the same way.");
  }
  if (command.m_Return.Value == CL_SUCCESS) {
    UpdateCreatedHandles(command.GetName(), command.m_out_devices);
  } else {
    DiscardOutput(command.m_out_devices);
    DiscardOutput(count);
  }
}

} // namespace

void clCreateSubDevicesRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_in_device);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    ReplaySubDevices(command, command.m_num_devices, command.m_num_devices_ret,
                     g_DispatchTable.clCreateSubDevices.load(std::memory_order_acquire),
                     CL_DEVICE_PARTITION_PROPERTIES);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

void clCreateSubDevicesEXTRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_in_device);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    ReplaySubDevices(command, command.m_num_entries, command.m_num_devices,
                     g_DispatchTable.clCreateSubDevicesEXT.load(std::memory_order_acquire),
                     CL_DEVICE_PARTITION_TYPES_EXT);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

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

void clCreateBufferWithPropertiesINTELRunner::Run() {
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
        g_DispatchTable.clCreateBufferWithPropertiesINTEL.load(std::memory_order_acquire)(
            command.m_context.Value, InputPointer(command.m_properties), command.m_flags.Value,
            command.m_size.Value, InputPointer(command.m_host_ptr),
            OutputPointer(command.m_errcode_ret, 1));
    UpdateCreatedHandle(command.m_Return);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  KeepHostMemory(manager, command.m_Return.Value, MemFlagsOf(command), command.m_host_ptr);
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
    HoldParent(command.m_Return, command.m_image_desc);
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
    HoldParent(command.m_Return, command.m_image_desc);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  KeepHostMemory(manager, command);
}

void clCreateImageWithPropertiesINTELRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_context);
    UpdateHandle(command.m_properties);
    UpdateHandle(command.m_imageDesc);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    command.m_Return.Value =
        g_DispatchTable.clCreateImageWithPropertiesINTEL.load(std::memory_order_acquire)(
            command.m_context.Value, InputPointer(command.m_properties), command.m_flags.Value,
            InputPointer(command.m_imageFormat), InputPointer(command.m_imageDesc),
            InputPointer(command.m_hostPtr), OutputPointer(command.m_errcode_ret, 1));
    UpdateCreatedHandle(command.m_Return);
    HoldParent(command.m_Return, command.m_imageDesc);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  KeepHostMemory(manager, command.m_Return.Value, MemFlagsOf(command), command.m_hostPtr);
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
  if (Deferred(*this, command, command.m_blocking_read.Value)) {
    return;
  }
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_buffer);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  const cl_bool blocking = command.m_blocking_read.Value;
  EnqueuedMemory memory;
  cl_event own = nullptr;
  if (manager.ExecuteCommands()) {
    void* ptr = command.m_ptr.InHostMemory ? memory.FillHost(command.m_size.Value)
                                           : SvmAddress(command.m_ptr.Value);
    command.m_Return.Value = g_DispatchTable.clEnqueueReadBuffer.load(std::memory_order_acquire)(
        command.m_command_queue.Value, command.m_buffer.Value, NonBlocking(blocking),
        command.m_offset.Value, command.m_size.Value, ptr, command.m_num_events_in_wait_list.Value,
        InputPointer(command.m_event_wait_list), EventOf(command.m_event, blocking, own));
    UpdateEnqueuedEvent("clEnqueueReadBuffer", command.m_Return.Value, command.m_event);
  }
  PostEnqueue(manager, command, blocking, command.m_Return.Value == CL_SUCCESS, own,
              std::move(memory));
}

void clEnqueueWriteBufferRunner::Run() {
  CheckDecoded();
  if (Deferred(*this, command, command.m_blocking_write.Value)) {
    return;
  }
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_buffer);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  const cl_bool blocking = command.m_blocking_write.Value;
  cl_event own = nullptr;
  if (manager.ExecuteCommands()) {
    if (uint8_t* storage =
            command.m_ptr.InHostMemory ? BufferStorage(command.m_buffer.Value) : nullptr) {
      TranslateAddresses("clEnqueueWriteBuffer", command.m_ptr.Data,
                         storage + command.m_offset.Value);
    }
    command.m_Return.Value = g_DispatchTable.clEnqueueWriteBuffer.load(std::memory_order_acquire)(
        command.m_command_queue.Value, command.m_buffer.Value, NonBlocking(blocking),
        command.m_offset.Value, command.m_size.Value, InputPointer(command.m_ptr),
        command.m_num_events_in_wait_list.Value, InputPointer(command.m_event_wait_list),
        EventOf(command.m_event, blocking, own));
    UpdateEnqueuedEvent("clEnqueueWriteBuffer", command.m_Return.Value, command.m_event);
  }
  PostEnqueue(manager, command, blocking, command.m_Return.Value == CL_SUCCESS, own,
              {.Read = &command.m_ptr.Data});
}

// The offset of the pattern in the buffer is a multiple of its size, so each word of the pattern
// is aligned in the buffer as it is in the pattern.
void clEnqueueFillBufferRunner::Run() {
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
    if (uint8_t* storage =
            command.m_pattern.InHostMemory ? BufferStorage(command.m_buffer.Value) : nullptr) {
      TranslateAddresses("clEnqueueFillBuffer", command.m_pattern.Data,
                         storage + command.m_offset.Value);
    }
    command.m_Return.Value = g_DispatchTable.clEnqueueFillBuffer.load(std::memory_order_acquire)(
        command.m_command_queue.Value, command.m_buffer.Value, InputPointer(command.m_pattern),
        command.m_pattern_size.Value, command.m_offset.Value, command.m_size.Value,
        command.m_num_events_in_wait_list.Value, InputPointer(command.m_event_wait_list),
        OutputHandles(command.m_event, 1));
    UpdateEnqueuedEvent("clEnqueueFillBuffer", command.m_Return.Value, command.m_event);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

namespace {

// The coordinates of an origin or a region of the stream, zero for those it does not hold: an
// origin of an image has room for four, of which the fourth is the mip level of a mipmapped 2D
// image array or 3D image (ImageOriginCount). False if the stream holds fewer than three.
template <size_t N>
bool Coordinates(const ArrayArgument<uint64_t>& arg, size_t (&coordinates)[N]) {
  if (!arg.HasValue || arg.Data.size() < 3) {
    return false;
  }
  for (size_t i = 0; i < N; ++i) {
    coordinates[i] = i < arg.Data.size() ? static_cast<size_t>(arg.Data[i]) : 0;
  }
  return true;
}

// The bytes a read of a region of an image fills: as many as the region takes. The stream holds
// no size, so the player asks the driver for the size of a pixel, as the recorder did. A read of
// an image the driver does not know gets zero, for which FillHost gives one byte: the command
// fails.
size_t ImageReadBytes(cl_mem image,
                      const ArrayArgument<uint64_t>& region,
                      size_t rowPitch,
                      size_t slicePitch) {
  size_t extent[3]{};
  ImageProperties properties;
  if (!Coordinates(region, extent) || !QueryImageProperties(image, properties)) {
    return 0;
  }
  return ImageEnqueueExtent(properties.ElementSize, properties.Type, extent, rowPitch, slicePitch);
}

// The pitch a map wrote, or zero if there is none.
size_t PitchOf(const ArrayArgument<uint64_t>& pitch) {
  return pitch.HasValue && !pitch.Data.empty() ? static_cast<size_t>(pitch.Data[0]) : 0;
}

// The offset of the byte at `origin` of a rectangle whose rows and slices lie `rowPitch` and
// `slicePitch` bytes apart, which are those of a region of `region` bytes for zero.
struct RectLayout {
  size_t RowPitch{};
  size_t SlicePitch{};
  RectLayout(const size_t (&region)[3], size_t rowPitch, size_t slicePitch)
      : RowPitch(rowPitch != 0 ? rowPitch : region[0]),
        SlicePitch(slicePitch != 0 ? slicePitch : region[1] * RowPitch) {}
  size_t Offset(const size_t (&origin)[3], size_t row, size_t slice) const {
    return origin[0] + (origin[1] + row) * RowPitch + (origin[2] + slice) * SlicePitch;
  }
};

} // namespace

void clEnqueueReadImageRunner::Run() {
  CheckDecoded();
  if (Deferred(*this, command, command.m_blocking_read.Value)) {
    return;
  }
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_image);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  const cl_bool blocking = command.m_blocking_read.Value;
  EnqueuedMemory memory;
  cl_event own = nullptr;
  if (manager.ExecuteCommands()) {
    void* ptr = nullptr;
    if (command.m_ptr.InHostMemory) {
      ptr = memory.FillHost(ImageReadBytes(command.m_image.Value, command.m_region,
                                           command.m_row_pitch.Value, command.m_slice_pitch.Value));
    } else {
      ptr = SvmAddress(command.m_ptr.Value);
    }
    size_t origin[4]{};
    size_t region[3]{};
    command.m_Return.Value = g_DispatchTable.clEnqueueReadImage.load(std::memory_order_acquire)(
        command.m_command_queue.Value, command.m_image.Value, NonBlocking(blocking),
        Coordinates(command.m_origin, origin) ? origin : nullptr,
        Coordinates(command.m_region, region) ? region : nullptr, command.m_row_pitch.Value,
        command.m_slice_pitch.Value, ptr, command.m_num_events_in_wait_list.Value,
        InputPointer(command.m_event_wait_list), EventOf(command.m_event, blocking, own));
    UpdateEnqueuedEvent("clEnqueueReadImage", command.m_Return.Value, command.m_event);
  }
  PostEnqueue(manager, command, blocking, command.m_Return.Value == CL_SUCCESS, own,
              std::move(memory));
}

void clEnqueueWriteImageRunner::Run() {
  CheckDecoded();
  if (Deferred(*this, command, command.m_blocking_write.Value)) {
    return;
  }
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_image);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  const cl_bool blocking = command.m_blocking_write.Value;
  cl_event own = nullptr;
  if (manager.ExecuteCommands()) {
    size_t origin[4]{};
    size_t region[3]{};
    command.m_Return.Value = g_DispatchTable.clEnqueueWriteImage.load(std::memory_order_acquire)(
        command.m_command_queue.Value, command.m_image.Value, NonBlocking(blocking),
        Coordinates(command.m_origin, origin) ? origin : nullptr,
        Coordinates(command.m_region, region) ? region : nullptr, command.m_input_row_pitch.Value,
        command.m_input_slice_pitch.Value, InputPointer(command.m_ptr),
        command.m_num_events_in_wait_list.Value, InputPointer(command.m_event_wait_list),
        EventOf(command.m_event, blocking, own));
    UpdateEnqueuedEvent("clEnqueueWriteImage", command.m_Return.Value, command.m_event);
  }
  PostEnqueue(manager, command, blocking, command.m_Return.Value == CL_SUCCESS, own,
              {.Read = &command.m_ptr.Data});
}

void clEnqueueReadBufferRectRunner::Run() {
  CheckDecoded();
  if (Deferred(*this, command, command.m_blocking_read.Value)) {
    return;
  }
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_buffer);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  const cl_bool blocking = command.m_blocking_read.Value;
  EnqueuedMemory memory;
  cl_event own = nullptr;
  if (manager.ExecuteCommands()) {
    size_t bufferOrigin[3]{};
    size_t hostOrigin[3]{};
    size_t region[3]{};
    const bool described = Coordinates(command.m_buffer_origin, bufferOrigin) &&
                           Coordinates(command.m_host_origin, hostOrigin) &&
                           Coordinates(command.m_region, region);
    void* ptr = nullptr;
    if (command.m_ptr.InHostMemory) {
      const size_t bytes = described
                               ? HostRectBytes(hostOrigin, region, command.m_host_row_pitch.Value,
                                               command.m_host_slice_pitch.Value)
                               : 0;
      ptr = memory.FillHost(bytes);
    } else {
      ptr = SvmAddress(command.m_ptr.Value);
    }
    command.m_Return.Value =
        g_DispatchTable.clEnqueueReadBufferRect.load(std::memory_order_acquire)(
            command.m_command_queue.Value, command.m_buffer.Value, NonBlocking(blocking),
            command.m_buffer_origin.HasValue ? bufferOrigin : nullptr,
            command.m_host_origin.HasValue ? hostOrigin : nullptr,
            command.m_region.HasValue ? region : nullptr, command.m_buffer_row_pitch.Value,
            command.m_buffer_slice_pitch.Value, command.m_host_row_pitch.Value,
            command.m_host_slice_pitch.Value, ptr, command.m_num_events_in_wait_list.Value,
            InputPointer(command.m_event_wait_list), EventOf(command.m_event, blocking, own));
    UpdateEnqueuedEvent("clEnqueueReadBufferRect", command.m_Return.Value, command.m_event);
  }
  PostEnqueue(manager, command, blocking, command.m_Return.Value == CL_SUCCESS, own,
              std::move(memory));
}

void clEnqueueWriteBufferRectRunner::Run() {
  CheckDecoded();
  if (Deferred(*this, command, command.m_blocking_write.Value)) {
    return;
  }
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_buffer);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  const cl_bool blocking = command.m_blocking_write.Value;
  cl_event own = nullptr;
  if (manager.ExecuteCommands()) {
    size_t bufferOrigin[3]{};
    size_t hostOrigin[3]{};
    size_t region[3]{};
    const bool bufferDescribed = Coordinates(command.m_buffer_origin, bufferOrigin);
    const bool hostDescribed = Coordinates(command.m_host_origin, hostOrigin);
    const bool regionDescribed = Coordinates(command.m_region, region);
    uint8_t* storage =
        bufferDescribed && hostDescribed && regionDescribed && command.m_ptr.InHostMemory
            ? BufferStorage(command.m_buffer.Value)
            : nullptr;
    if (storage != nullptr) {
      const RectLayout buffer(region, command.m_buffer_row_pitch.Value,
                              command.m_buffer_slice_pitch.Value);
      const RectLayout host(region, command.m_host_row_pitch.Value,
                            command.m_host_slice_pitch.Value);
      auto& data = command.m_ptr.Data;
      for (size_t slice = 0; slice < region[2]; ++slice) {
        for (size_t row = 0; row < region[1]; ++row) {
          const size_t offset = host.Offset(hostOrigin, row, slice);
          if (offset + region[0] <= data.size()) {
            TranslateAddresses("clEnqueueWriteBufferRect", data.data() + offset, region[0],
                               storage + buffer.Offset(bufferOrigin, row, slice));
          }
        }
      }
    }
    command.m_Return.Value =
        g_DispatchTable.clEnqueueWriteBufferRect.load(std::memory_order_acquire)(
            command.m_command_queue.Value, command.m_buffer.Value, NonBlocking(blocking),
            command.m_buffer_origin.HasValue ? bufferOrigin : nullptr,
            command.m_host_origin.HasValue ? hostOrigin : nullptr,
            command.m_region.HasValue ? region : nullptr, command.m_buffer_row_pitch.Value,
            command.m_buffer_slice_pitch.Value, command.m_host_row_pitch.Value,
            command.m_host_slice_pitch.Value, InputPointer(command.m_ptr),
            command.m_num_events_in_wait_list.Value, InputPointer(command.m_event_wait_list),
            EventOf(command.m_event, blocking, own));
    UpdateEnqueuedEvent("clEnqueueWriteBufferRect", command.m_Return.Value, command.m_event);
  }
  PostEnqueue(manager, command, blocking, command.m_Return.Value == CL_SUCCESS, own,
              {.Read = &command.m_ptr.Data});
}

// The command keeps the address the map of the stream returned, which the unmap of the
// stream names; the driver's address is kept by HostMemoryService.
void clEnqueueMapImageRunner::Run() {
  CheckDecoded();
  if (Deferred(*this, command, command.m_blocking_map.Value)) {
    return;
  }
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_image);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  const cl_bool blocking = command.m_blocking_map.Value;
  cl_event own = nullptr;
  bool succeeded = false;
  EnqueuedMemory memory;
  if (manager.ExecuteCommands()) {
    size_t origin[4]{};
    size_t region[3]{};
    MappedRegion mappedRegion;
    mappedRegion.RecordedRowPitch = PitchOf(command.m_image_row_pitch);
    mappedRegion.RecordedSlicePitch = PitchOf(command.m_image_slice_pitch);
    void* mapped = g_DispatchTable.clEnqueueMapImage.load(std::memory_order_acquire)(
        command.m_command_queue.Value, command.m_image.Value, NonBlocking(blocking),
        command.m_map_flags.Value, Coordinates(command.m_origin, origin) ? origin : nullptr,
        Coordinates(command.m_region, region) ? region : nullptr,
        OutputPointer(command.m_image_row_pitch, 1), OutputPointer(command.m_image_slice_pitch, 1),
        command.m_num_events_in_wait_list.Value, InputPointer(command.m_event_wait_list),
        EventOf(command.m_event, blocking, own), OutputPointer(command.m_errcode_ret, 1));
    succeeded = mapped != nullptr;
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
      if ((command.m_map_flags.Value & CL_MAP_READ) != 0 && mappedRegion.Rows != 0 &&
          mappedRegion.Slices != 0) {
        memory.Mapped = mapped;
        memory.MappedSize = (mappedRegion.Slices - 1) * mappedRegion.SlicePitch +
                            (mappedRegion.Rows - 1) * mappedRegion.RowPitch + mappedRegion.RowBytes;
      }
      manager.GetHostMemoryService().Mapped(command.m_image.Key, command.m_Return.Value,
                                            mappedRegion);
    } else {
      WarnMapFailed("clEnqueueMapImage", command.m_image.Key, command.m_Return.Value);
      DiscardOutput(command.m_event);
      DiscardOutput(command.m_image_row_pitch);
      DiscardOutput(command.m_image_slice_pitch);
    }
  }
  PostEnqueue(manager, command, blocking, succeeded, own, std::move(memory));
}

// The command keeps the address the map of the stream returned, which the unmap of the
// stream names; the driver's address is kept by HostMemoryService.
void clEnqueueMapBufferRunner::Run() {
  CheckDecoded();
  if (Deferred(*this, command, command.m_blocking_map.Value)) {
    return;
  }
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_buffer);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  const cl_bool blocking = command.m_blocking_map.Value;
  cl_event own = nullptr;
  bool succeeded = false;
  EnqueuedMemory memory;
  if (manager.ExecuteCommands()) {
    void* mapped = g_DispatchTable.clEnqueueMapBuffer.load(std::memory_order_acquire)(
        command.m_command_queue.Value, command.m_buffer.Value, NonBlocking(blocking),
        command.m_map_flags.Value, command.m_offset.Value, command.m_size.Value,
        command.m_num_events_in_wait_list.Value, InputPointer(command.m_event_wait_list),
        EventOf(command.m_event, blocking, own), OutputPointer(command.m_errcode_ret, 1));
    succeeded = mapped != nullptr;
    if (mapped != nullptr) {
      UpdateCreatedHandles("clEnqueueMapBuffer", command.m_event);
      if ((command.m_map_flags.Value & CL_MAP_READ) != 0) {
        memory.Mapped = mapped;
        memory.MappedSize = command.m_size.Value;
      }
      manager.GetHostMemoryService().Mapped(command.m_buffer.Key, command.m_Return.Value,
                                            MappedRegion{mapped});
    } else {
      WarnMapFailed("clEnqueueMapBuffer", command.m_buffer.Key, command.m_Return.Value);
      DiscardOutput(command.m_event);
    }
  }
  PostEnqueue(manager, command, blocking, succeeded, own, std::move(memory));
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
      if (!region->IsImage) {
        TranslateAddresses("clEnqueueUnmapMemObject", command.m_mapped_ptr.Data, mapped);
      }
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

// The command keeps the address of the stream, which the commands after it name. Memory the
// application did not get when it was recorded is freed again.
void clSVMAllocRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_context);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    void* allocated = g_DispatchTable.clSVMAlloc.load(std::memory_order_acquire)(
        command.m_context.Value, command.m_flags.Value, command.m_size.Value,
        command.m_alignment.Value);
    // Fine-grained memory is what the recorder takes for zero pages.
    KeepAllocated("clSVMAlloc", command, allocated,
                  (command.m_flags.Value & CL_MEM_SVM_FINE_GRAIN_BUFFER) != 0,
                  g_DispatchTable.clSVMFree.load(std::memory_order_acquire));
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

void clSVMFreeRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_context);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    const uint64_t recorded = command.m_svm_pointer.Value;
    void* replayed = SvmService::Get().Find(recorded);
    if (recorded != 0 && replayed == nullptr) {
      WarnUnknownSvmFree("clSVMFree");
    } else {
      GetCallbackFrees().WaitBeforeFree(recorded);
      g_DispatchTable.clSVMFree.load(std::memory_order_acquire)(command.m_context.Value, replayed);
      SvmService::Get().Freed(recorded);
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

namespace {

// clDeviceMemAllocINTEL, clHostMemAllocINTEL and clSharedMemAllocINTEL, `name`, as
// clSVMAllocRunner; `allocate` calls the driver. Host and shared memory, which the recorder takes
// for zero pages, is zeroed if `zero` (ZeroPages).
template <typename CommandT, typename Allocate>
void RunUsmAlloc(const char* name, CommandT& command, bool zero, Allocate allocate) {
  auto& manager = PlayerManager::Get();
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    KeepAllocated(name, command, allocate(), zero,
                  g_DispatchTable.clMemFreeINTEL.load(std::memory_order_acquire));
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

} // namespace

void clDeviceMemAllocINTELRunner::Run() {
  CheckDecoded();
  if (PlayerManager::Get().ExecuteCommands()) {
    UpdateHandle(command.m_context);
    UpdateHandle(command.m_device);
    UpdateHandle(command.m_properties);
  }
  RunUsmAlloc("clDeviceMemAllocINTEL", command, false, [&] {
    return g_DispatchTable.clDeviceMemAllocINTEL.load(std::memory_order_acquire)(
        command.m_context.Value, command.m_device.Value, InputPointer(command.m_properties),
        command.m_size.Value, command.m_alignment.Value, OutputPointer(command.m_errcode_ret, 1));
  });
}

void clHostMemAllocINTELRunner::Run() {
  CheckDecoded();
  if (PlayerManager::Get().ExecuteCommands()) {
    UpdateHandle(command.m_context);
    UpdateHandle(command.m_properties);
  }
  RunUsmAlloc("clHostMemAllocINTEL", command, true, [&] {
    return g_DispatchTable.clHostMemAllocINTEL.load(std::memory_order_acquire)(
        command.m_context.Value, InputPointer(command.m_properties), command.m_size.Value,
        command.m_alignment.Value, OutputPointer(command.m_errcode_ret, 1));
  });
}

void clSharedMemAllocINTELRunner::Run() {
  CheckDecoded();
  if (PlayerManager::Get().ExecuteCommands()) {
    UpdateHandle(command.m_context);
    UpdateHandle(command.m_device);
    UpdateHandle(command.m_properties);
  }
  RunUsmAlloc("clSharedMemAllocINTEL", command, true, [&] {
    return g_DispatchTable.clSharedMemAllocINTEL.load(std::memory_order_acquire)(
        command.m_context.Value, command.m_device.Value, InputPointer(command.m_properties),
        command.m_size.Value, command.m_alignment.Value, OutputPointer(command.m_errcode_ret, 1));
  });
}

namespace {

// clMemFreeINTEL and clMemBlockingFreeINTEL, `name`, as clSVMFreeRunner. The memory of the
// stream is forgotten if the application freed it when the stream was recorded.
template <typename CommandT, typename RealFunction>
void RunUsmFree(const char* name, CommandT& command, RealFunction realFunction) {
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_context);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    const uint64_t recorded = command.m_ptr.Value;
    void* replayed = SvmService::Get().Find(recorded);
    if (recorded != 0 && replayed == nullptr) {
      WarnUnknownUsmFree(name);
    } else {
      const bool freed = command.m_Return.Value == CL_SUCCESS;
      GetCallbackFrees().WaitBeforeFree(recorded);
      command.m_Return.Value = realFunction(command.m_context.Value, replayed);
      if (freed) {
        SvmService::Get().Freed(recorded);
      }
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

} // namespace

void clMemFreeINTELRunner::Run() {
  CheckDecoded();
  RunUsmFree("clMemFreeINTEL", command,
             g_DispatchTable.clMemFreeINTEL.load(std::memory_order_acquire));
}

void clMemBlockingFreeINTELRunner::Run() {
  CheckDecoded();
  RunUsmFree("clMemBlockingFreeINTEL", command,
             g_DispatchTable.clMemBlockingFreeINTEL.load(std::memory_order_acquire));
}

// The unmap of the region finds the region the driver mapped by the address of the stream.
void clEnqueueSVMMapRunner::Run() {
  CheckDecoded();
  if (Deferred(*this, command, command.m_blocking_map.Value)) {
    return;
  }
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  const cl_bool blocking = command.m_blocking_map.Value;
  cl_event own = nullptr;
  if (manager.ExecuteCommands()) {
    void* address = InputPointer(command.m_svm_ptr);
    command.m_Return.Value = g_DispatchTable.clEnqueueSVMMap.load(std::memory_order_acquire)(
        command.m_command_queue.Value, NonBlocking(blocking), command.m_flags.Value, address,
        command.m_size.Value, command.m_num_events_in_wait_list.Value,
        InputPointer(command.m_event_wait_list), EventOf(command.m_event, blocking, own));
    if (command.m_Return.Value == CL_SUCCESS) {
      UpdateCreatedHandles("clEnqueueSVMMap", command.m_event);
      manager.GetHostMemoryService().Mapped(SVM_REGIONS, command.m_svm_ptr.Value,
                                            MappedRegion{address});
    } else {
      DiscardOutput(command.m_event);
    }
  }
  PostEnqueue(manager, command, blocking, command.m_Return.Value == CL_SUCCESS, own);
}

void clEnqueueSVMUnmapRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    auto& hostMemory = manager.GetHostMemoryService();
    const MappedRegion* region = hostMemory.FindMapped(SVM_REGIONS, command.m_svm_ptr.Value);
    void* address = nullptr;
    if (region != nullptr) {
      address = region->Address;
      if (command.m_svm_ptr.HasData) {
        TranslateAddresses("clEnqueueSVMUnmap", command.m_svm_ptr.Data, address);
        CopyToMappedRegion(*region, command.m_svm_ptr.Data);
      }
    } else {
      address = SvmAddress(command.m_svm_ptr.Value);
      if (command.m_svm_ptr.HasData) {
        LOG_WARNING << "clEnqueueSVMUnmap: the shared virtual memory at "
                    << reinterpret_cast<void*>(command.m_svm_ptr.Value)
                    << " is not mapped in the replay; the data written to it is lost.";
      }
    }
    command.m_Return.Value = g_DispatchTable.clEnqueueSVMUnmap.load(std::memory_order_acquire)(
        command.m_command_queue.Value, address, command.m_num_events_in_wait_list.Value,
        InputPointer(command.m_event_wait_list), OutputHandles(command.m_event, 1));
    if (command.m_Return.Value == CL_SUCCESS) {
      UpdateCreatedHandles("clEnqueueSVMUnmap", command.m_event);
      hostMemory.Unmapped(SVM_REGIONS, command.m_svm_ptr.Value);
    } else {
      DiscardOutput(command.m_event);
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

// Given a callback, the application frees the memory in it, by commands the stream holds; the
// driver gets a callback that does nothing then (see CallbackFrees). An address of memory the
// replay did not allocate is left out, so that the driver is not asked to free it; if no
// address is left, a marker with the wait list of the command takes its place, for its event.
// Without a callback, the driver frees the memory when the command completed, and the
// addresses of the stream are those of the memory until then (see SvmService).
void clEnqueueSVMFreeRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    auto& svm = SvmService::Get();
    std::vector<void*> known;
    SvmService::Allocations allocations;
    for (const uint64_t recorded : command.m_svm_pointers.Value) {
      void* replayed = svm.Find(recorded);
      if (recorded == 0 || replayed != nullptr) {
        known.push_back(replayed);
        allocations.emplace_back(recorded, svm.AllocationAt(recorded));
      } else {
        WarnUnknownSvmFree("clEnqueueSVMFree");
      }
    }
    cl_event* event = OutputHandles(command.m_event, 1);
    cl_event completion = nullptr;
    if (known.empty() && !command.m_svm_pointers.Value.empty()) {
      command.m_Return.Value =
          g_DispatchTable.clEnqueueMarkerWithWaitList.load(std::memory_order_acquire)(
              command.m_command_queue.Value, command.m_num_events_in_wait_list.Value,
              InputPointer(command.m_event_wait_list), event);
    } else {
      command.m_Return.Value = g_DispatchTable.clEnqueueSVMFree.load(std::memory_order_acquire)(
          command.m_command_queue.Value, static_cast<cl_uint>(known.size()),
          known.empty() ? nullptr : known.data(), ReplayCallback(command.m_pfn_free_func),
          ReplayUserData(command.m_user_data), command.m_num_events_in_wait_list.Value,
          InputPointer(command.m_event_wait_list), event != nullptr ? event : &completion);
    }
    if (command.m_Return.Value == CL_SUCCESS) {
      UpdateCreatedHandles("clEnqueueSVMFree", command.m_event);
      const cl_event done = event != nullptr ? *event : completion;
      if (command.m_pfn_free_func.Value == 0) {
        svm.FreedWhenComplete(g_DispatchTable.clSetEventCallback.load(std::memory_order_acquire),
                              done, std::move(allocations));
      } else if (done != nullptr) {
        for (const auto& [recorded, id] : allocations) {
          if (recorded != 0) {
            GetCallbackFrees().Queued(recorded, done);
          }
        }
      }
    } else {
      DiscardOutput(command.m_event);
    }
    if (completion != nullptr) {
      g_DispatchTable.clReleaseEvent.load(std::memory_order_acquire)(completion);
    }
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

namespace {

// clEnqueueSVMMemFill and clEnqueueMemFillINTEL, `name`, which take the same arguments and fill
// the memory at `destination`, an argument of `command`. The destination is aligned to the size
// of the pattern, so each word of the pattern is aligned at the destination as it is in the
// pattern.
template <typename CommandT, typename RealFunction>
void RunFill(const char* name,
             CommandT& command,
             SvmPointerArgument& destination,
             RealFunction realFunction) {
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  if (manager.ExecuteCommands()) {
    void* filled = InputPointer(destination);
    TranslateAddresses(name, command.m_pattern.Data, filled);
    command.m_Return.Value = realFunction(
        command.m_command_queue.Value, filled, InputPointer(command.m_pattern),
        command.m_pattern_size.Value, command.m_size.Value, command.m_num_events_in_wait_list.Value,
        InputPointer(command.m_event_wait_list), OutputHandles(command.m_event, 1));
    UpdateEnqueuedEvent(name, command.m_Return.Value, command.m_event);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

} // namespace

void clEnqueueSVMMemFillRunner::Run() {
  CheckDecoded();
  RunFill("clEnqueueSVMMemFill", command, command.m_svm_ptr,
          g_DispatchTable.clEnqueueSVMMemFill.load(std::memory_order_acquire));
}

void clEnqueueMemFillINTELRunner::Run() {
  CheckDecoded();
  RunFill("clEnqueueMemFillINTEL", command, command.m_dst_ptr,
          g_DispatchTable.clEnqueueMemFillINTEL.load(std::memory_order_acquire));
}

namespace {

// The address the driver gets for the destination of a copy. An address in the memory of the
// host is `room`, memory of the player.
void* CopyDestination(const SvmOrHostPointerArgument& arg,
                      std::vector<uint8_t>& room,
                      size_t size) {
  if (!arg.InHostMemory) {
    return SvmAddress(arg.Value);
  }
  if (arg.Value == 0) {
    return nullptr;
  }
  room.resize(std::max<size_t>(size, 1));
  return room.data();
}

// clEnqueueSVMMemcpy and clEnqueueMemcpyINTEL, `name`, which take the same arguments and
// which the application called with `blocking`. The layers see the memory of the host a
// blocking copy that succeeded filled.
template <typename CommandT, typename RealFunction>
void RunCopy(const char* name, CommandT& command, cl_bool blocking, RealFunction realFunction) {
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
    UpdateHandle(command.m_event_wait_list);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  EnqueuedMemory memory{.Read = &command.m_src_ptr.Data};
  cl_event own = nullptr;
  if (manager.ExecuteCommands()) {
    void* dst = CopyDestination(command.m_dst_ptr, memory.Filled, command.m_size.Value);
    if (!memory.Filled.empty()) {
      memory.Exposed = command.m_size.Value;
    }
    auto& source = command.m_src_ptr;
    if (source.InHostMemory) {
      TranslateAddresses(name, source.Data, dst);
    }
    command.m_Return.Value = realFunction(
        command.m_command_queue.Value, NonBlocking(blocking), dst, InputPointer(source),
        command.m_size.Value, command.m_num_events_in_wait_list.Value,
        InputPointer(command.m_event_wait_list), EventOf(command.m_event, blocking, own));
    UpdateEnqueuedEvent(name, command.m_Return.Value, command.m_event);
  }
  PostEnqueue(manager, command, blocking, command.m_Return.Value == CL_SUCCESS, own,
              std::move(memory));
}

} // namespace

void clEnqueueSVMMemcpyRunner::Run() {
  CheckDecoded();
  if (Deferred(*this, command, command.m_blocking_copy.Value)) {
    return;
  }
  RunCopy("clEnqueueSVMMemcpy", command, command.m_blocking_copy.Value,
          g_DispatchTable.clEnqueueSVMMemcpy.load(std::memory_order_acquire));
}

void clEnqueueMemcpyINTELRunner::Run() {
  CheckDecoded();
  if (Deferred(*this, command, command.m_blocking.Value)) {
    return;
  }
  RunCopy("clEnqueueMemcpyINTEL", command, command.m_blocking.Value,
          g_DispatchTable.clEnqueueMemcpyINTEL.load(std::memory_order_acquire));
}

// clFinish waits for the commands its queue got before the call, and not for those other
// threads enqueued while it waited, which the stream holds before the
// BlockingCallReturnedCommand of the call. The runner enqueues a marker at the call and waits
// for it there, where the layers get the command (see blockingCallService.h).
void clFinishRunner::Run() {
  CheckDecoded();
  auto& manager = PlayerManager::Get();
  if (manager.ExecuteCommands()) {
    UpdateHandle(command.m_command_queue);
  }
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  cl_event marker = nullptr;
  if (manager.ExecuteCommands()) {
    const cl_command_queue queue = command.m_command_queue.Value;
    command.m_Return.Value = g_DispatchTable.clEnqueueMarkerWithWaitList.load(
        std::memory_order_acquire)(queue, 0, nullptr, &marker);
    if (command.m_Return.Value != CL_SUCCESS) {
      marker = nullptr;
    } else {
      manager.GetHostMemoryService().FinishCalled(command.m_command_queue.Key, marker);
      command.m_Return.Value = g_DispatchTable.clFlush.load(std::memory_order_acquire)(queue);
    }
  }
  auto call = std::make_shared<clFinishCommand>(std::move(command));
  auto finish = [call](bool completed) {
    auto& manager = PlayerManager::Get();
    if (completed) {
      manager.GetHostMemoryService().Waited();
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(*call);
    }
  };
  manager.GetBlockingCallService().Called(call->GetName(), call->m_ThreadId, call->m_Key, marker,
                                          marker != nullptr, std::move(finish),
                                          &call->m_Return.Value);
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
