// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "usmMemoryCapture.h"

#include "captureManager.h"
#include "clDispatchAuto.h"
#include "commandsAuto.h"
#include "commandsCustom.h"
#include "configurator.h"
#include "extensionFunctions.h"
#include "handleMapService.h"
#include "hostPtrMemoryCapture.h"
#include "hostPtrObjectService.h"
#include "recorderWrappers.h"
#include "svmService.h"
#include "usmCallReservations.h"
#include "usmMemoryService.h"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace gits::opencl {

namespace {

uint64_t AddressOf(const void* pointer) {
  return reinterpret_cast<uintptr_t>(pointer);
}

// The calls of the thread that are in their wrappers, one for each UsmReservation.
thread_local UsmCallReservations t_Reserved;
// What the capture points of the call reserved, which its UsmReservation takes when the capture
// function returns it.
thread_local UsmMemoryService::Captured t_Captured;

UsmMemoryService::Captured TakeReservations() {
  return t_Reserved.TakeInnermost();
}

template <typename CommandT>
void GiveToLayers(CommandT& command) {
  CaptureManager& manager = CaptureManager::Get();
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

// Gives the layers a UsmWriterEventCommand for each held event UsmMemoryService recorded, and
// for each release if `releases`, at its key. A record of an event of the application is taken
// before the command that returned the event returned, while the event has its key.
void RecordWriterEvents(bool releases) {
  for (const auto& record : UsmMemoryService::Get().TakeEventRecords(releases)) {
    UsmWriterEventCommand command(GetCurrentThreadId());
    command.m_Key = record.Key;
    command.m_Released = record.Released;
    command.m_Queue.Key = record.QueueKey;
    if (record.Event != nullptr) {
      command.m_Event.Key = HandleMapService::Get().TryGetKey(record.Event);
    }
    GiveToLayers(command);
  }
}

bool HostWritesOnly() {
  return Configurator::Get().opencl.recorder.usmHostWritesOnly;
}

// Gives the layers a UsmMemoryUpdateCommand for each of `updates`, at the key it took, or the
// writes of `queue` of the update of a memory object (RecordMemObjectUpdate), and the
// UsmWriterEventCommands that came with them. A stream being recorded stops before updates
// that may hold what a device wrote (UsmMemoryService::Failure).
void Record(std::vector<UsmMemoryService::Update> updates, cl_command_queue queue = nullptr) {
  if (const auto failure = UsmMemoryService::Get().Failure()) {
    throw std::runtime_error(*failure + " The recording stops here.");
  }
  for (auto& update : updates) {
    if (update.MemObject != 0) {
      RecordMemObjectUpdate(std::move(update), queue);
      continue;
    }
    UsmMemoryUpdateCommand command(GetCurrentThreadId());
    command.m_Key = update.Key;
    command.m_Address = update.Address;
    command.m_WriterEvents = std::move(update.Events);
    if (!command.m_WriterEvents.empty() && !HostWritesOnly()) {
      WarnOnce("The application learnt from a callback of an event that a command which may "
               "write host or shared memory of cl_intel_unified_shared_memory ended, which the "
               "OpenCL recorder does not follow with OpenCL.Recorder.UsmHostWritesOnly set to "
               "false. What the host wrote to the memory since is recorded with what the "
               "device wrote to it, and the player waits for such commands before it writes "
               "the memory.");
    }
    for (auto& region : update.Regions) {
      auto& recorded = command.m_Regions.emplace_back();
      recorded.Offset = region.Offset;
      recorded.Data.HasValue = true;
      recorded.Data.Data = std::move(region.Data);
    }
    GiveToLayers(command);
  }
  RecordWriterEvents(true);
}

bool Tracking() {
  return RecordingEnabled() && UsmMemoryService::Get().HasAllocations();
}

// What the commands of a call reach at `address`, captured and reserved (see CaptureUsmAt).
UsmMemoryService::Captured CaptureAndReserveAt(const void* address, cl_command_queue queue) {
  if (address == nullptr || !Tracking()) {
    return {};
  }
  auto& usm = UsmMemoryService::Get();
  UsmMemoryService::Captured captured = usm.ResolveAt(AddressOf(address));
  Record(usm.CaptureAt(AddressOf(address), queue != nullptr), queue);
  usm.Reserve(captured);
  return captured;
}

// Whether `device` lets the host use memory of the capabilities `name` while a kernel uses it.
// The capabilities of a device do not change, so the driver is asked once for each.
bool AccessesConcurrently(cl_device_id device, cl_device_info name) {
  struct Known {
    cl_device_id Device{};
    cl_device_info Name{};
    bool Concurrent{};
  };
  static std::mutex mutex;
  static std::vector<Known> known;
  {
    const std::lock_guard lock(mutex);
    for (const Known& each : known) {
      if (each.Device == device && each.Name == name) {
        return each.Concurrent;
      }
    }
  }
  cl_device_unified_shared_memory_capabilities_intel capabilities = 0;
  if (g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire)(
          device, name, sizeof(capabilities), &capabilities, nullptr) != CL_SUCCESS) {
    return false;
  }
  const bool concurrent = (capabilities & CL_UNIFIED_SHARED_MEMORY_CONCURRENT_ACCESS_INTEL) != 0;
  const std::lock_guard lock(mutex);
  known.push_back({device, name, concurrent});
  return concurrent;
}

// The devices of each context the application allocated host or shared USM in, which do not
// change; a context is forgotten at each of its releases, as the last one may destroy it.
std::mutex g_ContextDevicesMutex;
std::vector<std::pair<cl_context, std::vector<cl_device_id>>> g_ContextDevices;

void ForgetContextDevices(cl_context context) {
  const std::lock_guard lock(g_ContextDevicesMutex);
  std::erase_if(g_ContextDevices, [&](const auto& known) { return known.first == context; });
}

std::vector<cl_device_id> ContextDevices(cl_context context) {
  {
    const std::lock_guard lock(g_ContextDevicesMutex);
    for (const auto& [known, devices] : g_ContextDevices) {
      if (known == context) {
        return devices;
      }
    }
  }
  const auto getContextInfo = g_DispatchTable.clGetContextInfo.load(std::memory_order_acquire);
  size_t size = 0;
  if (getContextInfo(context, CL_CONTEXT_DEVICES, 0, nullptr, &size) != CL_SUCCESS) {
    return {};
  }
  std::vector<cl_device_id> devices(size / sizeof(cl_device_id));
  if (getContextInfo(context, CL_CONTEXT_DEVICES, size, devices.data(), nullptr) != CL_SUCCESS) {
    return {};
  }
  ForgetContextDevices(context);
  const std::lock_guard lock(g_ContextDevicesMutex);
  g_ContextDevices.emplace_back(context, devices);
  return devices;
}

void WarnOfConcurrentAccess(cl_context context,
                            cl_device_id device,
                            cl_unified_shared_memory_type_intel type) {
  static std::atomic<bool> warned{false};
  if (warned.load(std::memory_order_acquire)) {
    return;
  }
  const std::vector<cl_device_id> devices =
      device != nullptr ? std::vector<cl_device_id>{device} : ContextDevices(context);
  const cl_device_info name = type == CL_MEM_TYPE_HOST_INTEL
                                  ? CL_DEVICE_HOST_MEM_CAPABILITIES_INTEL
                                  : CL_DEVICE_SINGLE_DEVICE_SHARED_MEM_CAPABILITIES_INTEL;
  for (const cl_device_id each : devices) {
    if (AccessesConcurrently(each, name)) {
      if (HostWritesOnly()) {
        RefuseForStream(
            type == CL_MEM_TYPE_HOST_INTEL ? "clHostMemAllocINTEL" : "clSharedMemAllocINTEL",
            "A device lets the host write host or shared memory of "
            "cl_intel_unified_shared_memory while a kernel uses it "
            "(CL_UNIFIED_SHARED_MEMORY_CONCURRENT_ACCESS_INTEL), so the OpenCL recorder cannot "
            "tell what the host wrote to it from what the device wrote "
            "(OpenCL.Recorder.UsmHostWritesOnly). Set to false, the option records each page "
            "the host wrote whole, with what a device wrote to it, which can hide the results "
            "of the replay, and not what the host writes while kernels run.",
            GIVEN_TO_LAYERS_AS_USUAL);
      }
      warned.store(true, std::memory_order_release);
      WarnOnce("A device lets the host use host or shared memory of "
               "cl_intel_unified_shared_memory while a kernel uses it "
               "(CL_UNIFIED_SHARED_MEMORY_CONCURRENT_ACCESS_INTEL). The OpenCL recorder takes "
               "what the host wrote before the commands that use the memory; what it writes "
               "while they run is not in the stream.");
      return;
    }
  }
}

// The event the command of `command` returned, or null if the application asked for none.
template <typename CommandT>
cl_event EventOf(const CommandT& command) {
  return command.m_event.HasValue && !command.m_event.Value.empty() ? command.m_event.Value[0]
                                                                    : nullptr;
}

// The memory of the host `object` uses, if UsmMemoryService follows it; otherwise 0.
uint64_t FollowedMemoryOf(const HandleArgument<cl_mem>& object) {
  auto& objects = HostPtrObjectService::Get();
  if (!objects.HasObjects()) {
    return 0;
  }
  const auto memory = objects.Find(object.Key);
  return memory && memory->Followed ? memory->Address : 0;
}

void RefuseWithoutMarker(const char* command) {
  RefuseForStream(command,
                  std::string("The OpenCL driver refused the marker the recorder enqueues after ") +
                      command +
                      " to tell when the command, which may use host or shared memory of "
                      "cl_intel_unified_shared_memory, ended. Record the stream on a system "
                      "with more resources.",
                  GIVEN_TO_LAYERS_AS_USUAL);
}

// Follows what kernels reach, the commands that may write host and shared memory or read it
// after they returned, and the points at which the application waited for commands (see
// usmMemoryService.h).
class UsmMemoryLayer : public Layer {
public:
  UsmMemoryLayer() : Layer("UsmMemoryLayer") {}

  void Post(clSetKernelArgMemPointerINTELCommand& command) override {
    SetPointerArg(command);
  }
  void Post(clSetKernelArgSVMPointerCommand& command) override {
    SetPointerArg(command);
  }
  void Post(clSetKernelArgCommand& command) override {
    if (command.m_Return.Value == CL_SUCCESS) {
      m_Usm.ClearKernelArg(command.m_kernel.Key, command.m_arg_index.Value);
    }
  }
  void Post(clSetKernelExecInfoCommand& command) override {
    if (command.m_Return.Value != CL_SUCCESS) {
      return;
    }
    const auto& value = command.m_param_value;
    const cl_kernel_exec_info name = command.m_param_name.Value;
    if (name == CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL || name == CL_KERNEL_EXEC_INFO_SVM_PTRS) {
      m_Usm.SetKernelPointers(command.m_kernel.Key, name, value.Pointers.Value);
    } else if ((name == CL_KERNEL_EXEC_INFO_INDIRECT_HOST_ACCESS_INTEL ||
                name == CL_KERNEL_EXEC_INFO_INDIRECT_SHARED_ACCESS_INTEL) &&
               value.Data.size() == sizeof(cl_bool)) {
      cl_bool enabled = CL_FALSE;
      std::memcpy(&enabled, value.Data.data(), sizeof(enabled));
      m_Usm.SetIndirectAccess(command.m_kernel.Key,
                              name == CL_KERNEL_EXEC_INFO_INDIRECT_SHARED_ACCESS_INTEL,
                              enabled != CL_FALSE);
    }
  }
  void Post(clCloneKernelCommand& command) override {
    if (command.m_Return.Key != 0) {
      m_Usm.CloneKernel(command.m_source_kernel.Key, command.m_Return.Key);
    }
  }

  void Post(clEnqueueNDRangeKernelCommand& command) override {
    WrittenByKernel("clEnqueueNDRangeKernel", command);
  }
  void Post(clEnqueueTaskCommand& command) override {
    WrittenByKernel("clEnqueueTask", command);
  }
  void Post(clEnqueueReadBufferCommand& command) override {
    WrittenAt("clEnqueueReadBuffer", command, command.m_ptr.Value, command.m_blocking_read.Value,
              FollowedMemoryOf(command.m_buffer));
  }
  void Post(clEnqueueReadBufferRectCommand& command) override {
    WrittenAt("clEnqueueReadBufferRect", command, command.m_ptr.Value,
              command.m_blocking_read.Value, FollowedMemoryOf(command.m_buffer));
  }
  void Post(clEnqueueReadImageCommand& command) override {
    WrittenAt("clEnqueueReadImage", command, command.m_ptr.Value, command.m_blocking_read.Value,
              FollowedMemoryOf(command.m_image));
  }
  void Post(clEnqueueSVMMemcpyCommand& command) override {
    ReadFrom("clEnqueueSVMMemcpy", command, command.m_src_ptr.Value, command.m_blocking_copy.Value);
    WrittenAt("clEnqueueSVMMemcpy", command, command.m_dst_ptr.Value, command.m_blocking_copy.Value,
              command.m_src_ptr.Value);
  }
  void Post(clEnqueueMemcpyINTELCommand& command) override {
    ReadFrom("clEnqueueMemcpyINTEL", command, command.m_src_ptr.Value, command.m_blocking.Value);
    WrittenAt("clEnqueueMemcpyINTEL", command, command.m_dst_ptr.Value, command.m_blocking.Value,
              command.m_src_ptr.Value);
  }
  void Post(clEnqueueSVMMemFillCommand& command) override {
    WrittenAt("clEnqueueSVMMemFill", command, command.m_svm_ptr.Value, CL_FALSE);
  }
  void Post(clEnqueueMemFillINTELCommand& command) override {
    WrittenAt("clEnqueueMemFillINTEL", command, command.m_dst_ptr.Value, CL_FALSE);
  }
  void Post(clEnqueueMemsetINTELCommand& command) override {
    WrittenAt("clEnqueueMemsetINTEL", command, command.m_dst_ptr.Value, CL_FALSE);
  }

  void Post(clEnqueueWriteBufferCommand& command) override {
    if (RecordsMemObjectUpdate()) {
      return;
    }
    ReadFrom("clEnqueueWriteBuffer", command, command.m_ptr.Value, command.m_blocking_write.Value);
    WaitedInBlockingCall(command.m_Return.Value == CL_SUCCESS &&
                         command.m_blocking_write.Value != CL_FALSE);
  }
  void Post(clEnqueueWriteBufferRectCommand& command) override {
    ReadFrom("clEnqueueWriteBufferRect", command, command.m_ptr.Value,
             command.m_blocking_write.Value);
    WaitedInBlockingCall(command.m_Return.Value == CL_SUCCESS &&
                         command.m_blocking_write.Value != CL_FALSE);
  }
  void Post(clEnqueueWriteImageCommand& command) override {
    if (RecordsMemObjectUpdate()) {
      return;
    }
    ReadFrom("clEnqueueWriteImage", command, command.m_ptr.Value, command.m_blocking_write.Value);
    WaitedInBlockingCall(command.m_Return.Value == CL_SUCCESS &&
                         command.m_blocking_write.Value != CL_FALSE);
  }
  void Post(clEnqueueMapBufferCommand& command) override {
    WaitedInBlockingCall(command.m_Return.Value != 0 && command.m_blocking_map.Value != CL_FALSE);
  }
  void Post(clEnqueueMapImageCommand& command) override {
    WaitedInBlockingCall(command.m_Return.Value != 0 && command.m_blocking_map.Value != CL_FALSE);
  }
  void Post(clEnqueueSVMMapCommand& command) override {
    WaitedInBlockingCall(command.m_Return.Value == CL_SUCCESS &&
                         command.m_blocking_map.Value != CL_FALSE);
  }
  void Post(clFinishCommand& command) override {
    WaitedInBlockingCall(command.m_Return.Value == CL_SUCCESS);
  }
  void Post(BlockingCallReturnedCommand&) override {
    if (!RecordsMemObjectUpdate()) {
      RecordWriterEvents(true);
    }
  }
  void Post(clWaitForEventsCommand& command) override {
    WaitedIf(command.m_Return.Value == CL_SUCCESS);
  }
  void Post(clGetEventInfoCommand& command) override {
    WaitedIf(command.m_Return.Value == CL_SUCCESS &&
             command.m_param_name.Value == CL_EVENT_COMMAND_EXECUTION_STATUS &&
             StatusTellsEnd(command.m_param_value));
  }
  // The driver has the end of a command once it completed.
  void Post(clGetEventProfilingInfoCommand& command) override {
    WaitedIf(command.m_Return.Value == CL_SUCCESS &&
             (command.m_param_name.Value == CL_PROFILING_COMMAND_END ||
              command.m_param_name.Value == CL_PROFILING_COMMAND_COMPLETE));
  }
  void Post(clMemBlockingFreeINTELCommand& command) override {
    WaitedIf(command.m_Return.Value == CL_SUCCESS);
  }
  void Post(clMemFreeINTELCommand&) override {
    RecordWriterEvents(true);
  }
  void Post(clSetEventCallbackCommand& command) override {
    if (command.m_Return.Value == CL_SUCCESS) {
      m_Usm.CallbackSet(command.m_event.Value);
    }
  }
  void Post(clReleaseContextCommand& command) override {
    if (command.m_Return.Value == CL_SUCCESS) {
      ForgetContextDevices(command.m_context.Value);
    }
  }

private:
  template <typename CommandT>
  void SetPointerArg(const CommandT& command) {
    if (command.m_Return.Value == CL_SUCCESS) {
      m_Usm.SetKernelArg(command.m_kernel.Key, command.m_arg_index.Value,
                         command.m_arg_value.Value);
    }
  }

  template <typename CommandT>
  void WrittenByKernel(const char* name, const CommandT& command) {
    if (command.m_Return.Value != CL_SUCCESS || !m_Usm.HasAllocations()) {
      return;
    }
    if (!m_Usm.WrittenByKernel(command.m_kernel.Key, command.m_command_queue.Value,
                               command.m_command_queue.Key, EventOf(command), false,
                               TakeReservations())) {
      RefuseWithoutMarker(name);
    }
    RecordWriterEvents(true);
  }

  // `command` writes through a pointer to `address` what it read from the memory at `source`, 0
  // for none.
  template <typename CommandT>
  void WrittenAt(const char* name,
                 const CommandT& command,
                 uint64_t address,
                 cl_bool blocking,
                 uint64_t source = 0) {
    if (command.m_Return.Value != CL_SUCCESS || !m_Usm.HasAllocations()) {
      return;
    }
    if (HostPtrObjectService::Get().HasObjects()) {
      m_Usm.WrittenThroughPointer(address, source, blocking != CL_FALSE);
    }
    if (!m_Usm.WrittenAt(address, command.m_command_queue.Value, command.m_command_queue.Key,
                         EventOf(command), blocking != CL_FALSE, false, TakeReservations())) {
      RefuseWithoutMarker(name);
    }
    RecordWriterEvents(blocking == CL_FALSE);
    WaitedInBlockingCall(blocking != CL_FALSE);
  }

  // A command that does not block may read its source after it returned (see
  // UsmMemoryService::ReadByCommandAt).
  template <typename CommandT>
  void ReadFrom(const char* name, const CommandT& command, uint64_t address, cl_bool blocking) {
    if (blocking != CL_FALSE || command.m_Return.Value != CL_SUCCESS || !m_Usm.HasAllocations()) {
      return;
    }
    if (!m_Usm.ReadByCommandAt(address, command.m_command_queue.Value, command.m_command_queue.Key,
                               EventOf(command))) {
      RefuseWithoutMarker(name);
    }
    RecordWriterEvents(true);
  }

  void WaitedIf(bool waited) {
    if (waited && m_Usm.HasAllocations()) {
      m_Usm.Waited();
      RecordWriterEvents(true);
    }
  }

  // The releases are recorded after the marker of where the call returned.
  void WaitedInBlockingCall(bool waited) {
    if (waited && m_Usm.HasAllocations()) {
      m_Usm.Waited();
    }
  }

  UsmMemoryService& m_Usm = UsmMemoryService::Get();
};

// A shared allocation of USM, or of fine-grained shared virtual memory if not `Usm`, which the
// recorder reads through `Device` of `Context`, or the first device of the context if null, and
// the identity UsmMemoryService gave it.
struct SharedAllocation {
  cl_context Context{};
  cl_device_id Device{};
  bool Usm{};
  uint64_t Id{};
};

// The shared allocations by their addresses. UsmMemoryService::Allocated keeps them under its
// lock, so nothing is locked under this one.
std::mutex g_SharedMutex;
std::map<uint64_t, SharedAllocation> g_Shared;

void KeepShared(uint64_t address, const SharedAllocation& allocation) {
  const std::lock_guard lock(g_SharedMutex);
  g_Shared[address] = allocation;
}

void ForgetShared(uint64_t address, uint64_t id) {
  const std::lock_guard lock(g_SharedMutex);
  const auto it = g_Shared.find(address);
  if (it != g_Shared.end() && it->second.Id == id) {
    g_Shared.erase(it);
  }
}

std::optional<SharedAllocation> FindShared(uint64_t address) {
  const std::lock_guard lock(g_SharedMutex);
  const auto it = g_Shared.find(address);
  if (it == g_Shared.end()) {
    return std::nullopt;
  }
  return it->second;
}

// The functions of cl_intel_unified_shared_memory a device read calls, of a platform.
struct UsmFunctions {
  clHostMemAllocINTEL_fn HostMemAlloc{};
  clMemFreeINTEL_fn MemFree{};
  clEnqueueMemcpyINTEL_fn EnqueueMemcpy{};
};

UsmFunctions UsmFunctionsOf(cl_platform_id platform) {
  static std::mutex mutex;
  static std::map<cl_platform_id, UsmFunctions> known;
  const std::lock_guard lock(mutex);
  const auto it = known.find(platform);
  if (it != known.end()) {
    return it->second;
  }
  const auto lookUp =
      g_DispatchTable.clGetExtensionFunctionAddressForPlatform.load(std::memory_order_acquire);
  UsmFunctions functions;
  functions.HostMemAlloc =
      reinterpret_cast<clHostMemAllocINTEL_fn>(lookUp(platform, "clHostMemAllocINTEL"));
  functions.MemFree = reinterpret_cast<clMemFreeINTEL_fn>(lookUp(platform, "clMemFreeINTEL"));
  functions.EnqueueMemcpy =
      reinterpret_cast<clEnqueueMemcpyINTEL_fn>(lookUp(platform, "clEnqueueMemcpyINTEL"));
  known[platform] = functions;
  return functions;
}

// Copies the `size` bytes of the shared allocation at `address` through a queue of its device,
// which the recorder makes for the copy, into host memory of USM, and then to `destination`.
// The queue has a low priority, for which the driver copies on a queue of compute rather than
// on a copy engine, which its handler of faults stops while other threads may wait for the
// lock it holds; a device without priorities is refused (DeviceReadRefusal).
bool ReadThroughDevice(uint64_t address, uint8_t* destination, size_t size, std::string& failure) {
  const auto fail = [&failure](const std::string& why) {
    failure = "The OpenCL recorder could not copy shared memory the driver moved to a device back "
              "through the device, so it cannot record what the host wrote to the memory before: " +
              why + ".";
    return false;
  };
  const std::optional<SharedAllocation> shared = FindShared(address);
  if (!shared) {
    return fail("the recorder knows no context of the memory");
  }
  const SharedAllocation& allocation = *shared;
  cl_device_id device = allocation.Device;
  if (device == nullptr) {
    const std::vector<cl_device_id> devices = ContextDevices(allocation.Context);
    if (devices.empty()) {
      return fail("clGetContextInfo returned no device of the context of the memory");
    }
    device = devices[0];
  }
  failure = DeviceReadRefusal(device);
  if (!failure.empty()) {
    return false;
  }
  cl_platform_id platform = nullptr;
  cl_int result = g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire)(
      device, CL_DEVICE_PLATFORM, sizeof(platform), &platform, nullptr);
  if (result != CL_SUCCESS) {
    return fail("clGetDeviceInfo of CL_DEVICE_PLATFORM failed with " + std::to_string(result));
  }
  const cl_queue_properties properties[] = {CL_QUEUE_PRIORITY_KHR, CL_QUEUE_PRIORITY_LOW_KHR, 0};
  const cl_command_queue queue = g_DispatchTable.clCreateCommandQueueWithProperties.load(
      std::memory_order_acquire)(allocation.Context, device, properties, &result);
  if (queue == nullptr || result != CL_SUCCESS) {
    return fail("clCreateCommandQueueWithProperties failed with " + std::to_string(result));
  }
  const void* source = reinterpret_cast<const void*>(static_cast<uintptr_t>(address));
  std::string why;
  if (allocation.Usm) {
    why = CopyThroughHostMemory(platform, allocation.Context, queue, source, destination, size);
  } else {
    result = g_DispatchTable.clEnqueueSVMMemcpy.load(std::memory_order_acquire)(
        queue, CL_TRUE, destination, source, size, 0, nullptr, nullptr);
    if (result != CL_SUCCESS) {
      why = "clEnqueueSVMMemcpy failed with " + std::to_string(result);
    }
  }
  g_DispatchTable.clReleaseCommandQueue.load(std::memory_order_acquire)(queue);
  if (!why.empty()) {
    return fail(why);
  }
  return true;
}

UsmDriver RealDriver() {
  UsmDriver driver;
  driver.CreateCommandKeys = [](uint64_t count) {
    return CaptureManager::Get().CreateCommandKeys(count);
  };
  driver.Ended = [](cl_event event) {
    cl_int status = CL_COMPLETE;
    const cl_int result = g_DispatchTable.clGetEventInfo.load(std::memory_order_acquire)(
        event, CL_EVENT_COMMAND_EXECUTION_STATUS, sizeof(status), &status, nullptr);
    if (result != CL_SUCCESS || status > CL_COMPLETE) {
      return false;
    }
    // What the command wrote is read next. A command that failed is not waited for.
    if (status != CL_COMPLETE) {
      return true;
    }
    if (UsmMemoryService::CallbackScope::Active()) {
      static std::once_flag warned;
      std::call_once(warned, [] {
        LOG_WARNING << "The OpenCL recorder cannot wait for a completed command in a callback of "
                       "the application and relies on its event status: what the command wrote, "
                       "if not yet in the host memory, is recorded as a write of the host.";
      });
      return true;
    }
    const cl_int waited = WaitForCompletedCommands(1, &event);
    if (waited == CL_SUCCESS) {
      return true;
    }
    // A later wait would take what the host writes meanwhile for what the command wrote.
    UsmMemoryService::Get().Fail(
        "The OpenCL recorder could not wait for a command that completed, error " +
        std::to_string(waited) +
        ", so it cannot tell what the host wrote to the memory the command wrote.");
    return false;
  };
  driver.QueueOf = [](cl_event event) {
    cl_command_queue queue = nullptr;
    g_DispatchTable.clGetEventInfo.load(std::memory_order_acquire)(event, CL_EVENT_COMMAND_QUEUE,
                                                                   sizeof(queue), &queue, nullptr);
    return queue;
  };
  driver.EnqueueMarker = [](cl_command_queue queue) {
    cl_event marker = nullptr;
    const cl_int result = g_DispatchTable.clEnqueueMarkerWithWaitList.load(
        std::memory_order_acquire)(queue, 0, nullptr, &marker);
    return result == CL_SUCCESS ? marker : nullptr;
  };
  driver.RetainEvent = [](cl_event event) {
    g_DispatchTable.clRetainEvent.load(std::memory_order_acquire)(event);
  };
  driver.ReleaseEvent = [](cl_event event) {
    g_DispatchTable.clReleaseEvent.load(std::memory_order_acquire)(event);
  };
  driver.Readable = [](uint64_t address, size_t size) {
    constexpr DWORD readable = PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ |
                               PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
    const auto* begin = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(address));
    const uint8_t* end = begin + size;
    for (const uint8_t* at = begin; at < end;) {
      MEMORY_BASIC_INFORMATION info{};
      if (VirtualQuery(at, &info, sizeof(info)) == 0 || info.State != MEM_COMMIT ||
          (info.Protect & readable) == 0 || (info.Protect & PAGE_GUARD) != 0) {
        return false;
      }
      at = static_cast<const uint8_t*>(info.BaseAddress) + info.RegionSize;
    }
    return true;
  };
  driver.ReadThroughDevice = ReadThroughDevice;
  driver.IsAddress = [](uint64_t value) {
    return SvmService::Get().FindIncludingEnd(value) != nullptr;
  };
  return driver;
}

// Runs after the handler of the driver made memory readable that the host touched (see
// UsmMemoryService), before the access that faulted.
LONG CALLBACK UsmAccessContinued(EXCEPTION_POINTERS* exception) {
  const EXCEPTION_RECORD* record = exception->ExceptionRecord;
  if (record->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && record->NumberParameters >= 2) {
    UsmMemoryService::Get().Faulted(record->ExceptionInformation[1]);
  }
  return EXCEPTION_CONTINUE_SEARCH;
}

// The handler runs first among those of the continue phase, which another one that ends the
// phase would otherwise hide. The recorder changes no protection of memory: the faults are
// those of the driver.
void WatchUsmAccesses() {
  static std::once_flag once;
  std::call_once(once, [] {
    if (AddVectoredContinueHandler(1, UsmAccessContinued) == nullptr) {
      RefuseForStream("clSharedMemAllocINTEL",
                      "The OpenCL recorder could not register a handler of the faults of "
                      "accesses to shared memory of cl_intel_unified_shared_memory, through "
                      "which it learns that the driver moved the memory back to the host.",
                      GIVEN_TO_LAYERS_AS_USUAL);
    }
  });
}

} // namespace

cl_int CL_API_CALL WaitForCompletedCommands(cl_uint count, const cl_event* events) {
  if (UsmMemoryService::CallbackScope::Active()) {
    return CL_SUCCESS;
  }
  return g_DispatchTable.clWaitForEvents.load(std::memory_order_acquire)(count, events);
}

bool QueueOfContext(cl_command_queue queue, cl_context context) {
  cl_context queueContext = nullptr;
  return queue != nullptr && context != nullptr &&
         g_DispatchTable.clGetCommandQueueInfo.load(std::memory_order_acquire)(
             queue, CL_QUEUE_CONTEXT, sizeof(queueContext), &queueContext, nullptr) == CL_SUCCESS &&
         queueContext == context;
}

std::string CopyThroughHostMemory(cl_platform_id platform,
                                  cl_context context,
                                  cl_command_queue queue,
                                  const void* source,
                                  uint8_t* destination,
                                  size_t size) {
  const UsmFunctions usm = UsmFunctionsOf(platform);
  if (!usm.HostMemAlloc || !usm.MemFree || !usm.EnqueueMemcpy) {
    return "the platform returned no clHostMemAllocINTEL, clMemFreeINTEL or clEnqueueMemcpyINTEL";
  }
  cl_int result = CL_SUCCESS;
  void* staging = usm.HostMemAlloc(context, nullptr, size, 0, &result);
  if (staging == nullptr) {
    return "clHostMemAllocINTEL of " + std::to_string(size) + " bytes failed with " +
           std::to_string(result);
  }
  result = usm.EnqueueMemcpy(queue, CL_TRUE, staging, source, size, 0, nullptr, nullptr);
  if (result == CL_SUCCESS) {
    std::memcpy(destination, staging, size);
  }
  usm.MemFree(context, staging);
  if (result != CL_SUCCESS) {
    return "clEnqueueMemcpyINTEL failed with " + std::to_string(result);
  }
  return {};
}

std::string DeviceReadRefusal(cl_device_id device) {
  static std::mutex mutex;
  static std::map<cl_device_id, bool> priorityHints;
  const std::lock_guard lock(mutex);
  auto it = priorityHints.find(device);
  if (it == priorityHints.end()) {
    const auto getDeviceInfo = g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire);
    size_t size = 0;
    cl_int result = getDeviceInfo(device, CL_DEVICE_EXTENSIONS, 0, nullptr, &size);
    std::string extensions(size, '\0');
    if (result == CL_SUCCESS) {
      result = getDeviceInfo(device, CL_DEVICE_EXTENSIONS, size, extensions.data(), nullptr);
    }
    if (result != CL_SUCCESS) {
      return "The OpenCL recorder is to read shared memory of cl_intel_unified_shared_memory or "
             "fine-grained shared virtual memory through a device whose extensions it could not "
             "query (clGetDeviceInfo of CL_DEVICE_EXTENSIONS failed with " +
             std::to_string(result) +
             "), so it cannot tell whether the device supports cl_khr_priority_hints, which the "
             "read needs.";
    }
    extensions.resize(std::strlen(extensions.c_str()));
    const bool supported =
        (" " + extensions + " ").find(" cl_khr_priority_hints ") != std::string::npos;
    it = priorityHints.emplace(device, supported).first;
  }
  if (it->second) {
    return {};
  }
  return "The OpenCL recorder is to read shared memory of cl_intel_unified_shared_memory or "
         "fine-grained shared virtual memory through a device without cl_khr_priority_hints, as "
         "the driver moved the memory to the device or commands of another thread may use it. "
         "The recorder copies such memory on a queue of low priority (CL_QUEUE_PRIORITY_LOW_KHR), "
         "for which the driver copies on a queue of compute rather than on a copy engine, which "
         "its handler of faults may stop while other threads wait for the lock it holds. Record "
         "the stream on a system whose devices support cl_khr_priority_hints.";
}

UsmReservation::UsmReservation() {
  t_Reserved.Enter(std::exchange(t_Captured, {}));
}

UsmReservation::~UsmReservation() {
  t_Reserved.Leave(UsmMemoryService::Get());
}

UsmReservation CaptureUsmOfKernel(cl_kernel kernel, cl_command_queue queue) {
  if (!Tracking()) {
    return {};
  }
  const GITSKey key = HandleMapService::Get().TryGetKey(kernel);
  if (key == 0) {
    return {};
  }
  cl_context context = nullptr;
  if (queue != nullptr && HostPtrObjectService::Get().HasObjects()) {
    g_DispatchTable.clGetKernelInfo.load(std::memory_order_acquire)(
        kernel, CL_KERNEL_CONTEXT, sizeof(context), &context, nullptr);
  }
  const bool memObjects = QueueOfContext(queue, context);
  auto& usm = UsmMemoryService::Get();
  UsmMemoryService::Captured captured = usm.ResolveKernel(key);
  Record(usm.CaptureKernel(key, memObjects), memObjects ? queue : nullptr);
  usm.Reserve(captured);
  t_Captured = std::move(captured);
  return {};
}

UsmReservation CaptureUsmAt(const void* address, cl_command_queue queue) {
  t_Captured = CaptureAndReserveAt(address, queue);
  return {};
}

UsmReservation CaptureUsmOfCopy(void* destination, const void* source) {
  UsmMemoryService::Captured captured = CaptureAndReserveAt(source, nullptr);
  UsmMemoryService::Captured written = CaptureAndReserveAt(destination, nullptr);
  captured.insert(captured.end(), written.begin(), written.end());
  t_Captured = std::move(captured);
  return {};
}

void UsmWrittenAt(const char* command,
                  uint64_t address,
                  cl_command_queue queue,
                  GITSKey queueKey,
                  cl_event event,
                  bool blocking) {
  auto& usm = UsmMemoryService::Get();
  if (!usm.WrittenAt(address, queue, queueKey, event, blocking, true)) {
    RefuseWithoutMarker(command);
  }
  RecordWriterEvents(!blocking);
}

void UsmReadByCommandAt(const char* command,
                        uint64_t address,
                        cl_command_queue queue,
                        GITSKey queueKey,
                        cl_event event) {
  if (!UsmMemoryService::Get().ReadByCommandAt(address, queue, queueKey, event)) {
    RefuseWithoutMarker(command);
  }
  RecordWriterEvents(true);
}

void CaptureUsmOfMemObject(const char* command, cl_mem_flags flags, const void* hostPtr) {
  if (hostPtr == nullptr || (flags & (CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR)) == 0 ||
      !Tracking() || !UsmMemoryService::Get().Contains(AddressOf(hostPtr))) {
    return;
  }
  if ((flags & CL_MEM_USE_HOST_PTR) != 0) {
    RefuseForStream(command,
                    std::string(command) +
                        " creates a memory object that uses host or shared memory of "
                        "cl_intel_unified_shared_memory or fine-grained shared virtual memory "
                        "(CL_MEM_USE_HOST_PTR). The host writes the memory without a command, "
                        "and kernels write it through the object, so a stream cannot hold what "
                        "either wrote. The OpenCL recorder does not support memory objects that "
                        "use such memory.",
                    GIVEN_TO_LAYERS_AS_USUAL);
    return;
  }
  // The command enqueues nothing, so the memory needs no reservation.
  Record(UsmMemoryService::Get().CaptureAt(AddressOf(hostPtr)));
}

void KeepUsmAllocation(cl_context context,
                       cl_device_id device,
                       void* allocated,
                       size_t size,
                       cl_unified_shared_memory_type_intel type) {
  SvmService::Get().Allocated(AddressOf(allocated), size, allocated);
  if (!RecordingEnabled()) {
    return;
  }
  if (type == CL_MEM_TYPE_DEVICE_INTEL) {
    UsmMemoryService::Get().Placed(AddressOf(allocated), size);
    return;
  }
  if (type == CL_MEM_TYPE_SHARED_INTEL) {
    WatchUsmAccesses();
    UsmMemoryService::Get().Allocated(AddressOf(allocated), size, true, [&](uint64_t id) {
      KeepShared(AddressOf(allocated), {context, device, true, id});
    });
  } else {
    UsmMemoryService::Get().Allocated(AddressOf(allocated), size, false);
  }
  WarnOfConcurrentAccess(context, device, type);
}

void CheckSvmAllocation(cl_svm_mem_flags flags) {
  if ((flags & CL_MEM_SVM_FINE_GRAIN_BUFFER) == 0 || (flags & CL_MEM_SVM_ATOMICS) == 0) {
    return;
  }
  if (HostWritesOnly()) {
    RefuseForStream(
        "clSVMAlloc",
        "clSVMAlloc asks for fine-grained shared virtual memory with atomics "
        "(CL_MEM_SVM_ATOMICS), which the host may write while a kernel uses it, so the OpenCL "
        "recorder cannot tell what the host wrote to it from what the device wrote "
        "(OpenCL.Recorder.UsmHostWritesOnly). Set to false, the option records each page the "
        "host wrote whole, with what a device wrote to it, which can hide the results of the "
        "replay, and not what the host writes while kernels run.",
        GIVEN_TO_LAYERS_AS_USUAL);
  } else if (RecordingEnabled()) {
    WarnOnce("clSVMAlloc asks for fine-grained shared virtual memory with atomics "
             "(CL_MEM_SVM_ATOMICS), which the host may use while a kernel uses it. The OpenCL "
             "recorder takes what the host wrote before the commands that use the memory; what "
             "it writes while they run is not in the stream.");
  }
}

void KeepSvmAllocation(cl_context context, void* allocated, size_t size, cl_svm_mem_flags flags) {
  SvmService::Get().Allocated(AddressOf(allocated), size, allocated);
  if (!RecordingEnabled()) {
    return;
  }
  if ((flags & CL_MEM_SVM_FINE_GRAIN_BUFFER) == 0) {
    UsmMemoryService::Get().Placed(AddressOf(allocated), size);
    return;
  }
  // The driver may move fine-grained memory to a device as it moves shared memory of USM.
  WatchUsmAccesses();
  UsmMemoryService::Get().Allocated(AddressOf(allocated), size, true, [&](uint64_t id) {
    KeepShared(AddressOf(allocated), {context, nullptr, false, id});
  });
}

bool KeepsHostWritesAt(const void* address) {
  return address != nullptr && Tracking() && UsmMemoryService::Get().Contains(AddressOf(address));
}

uint64_t UsmFreeing(const void* address) {
  return UsmMemoryService::Get().Freeing(AddressOf(address));
}

void UsmNotFreed(const void* address, uint64_t id) {
  UsmMemoryService::Get().NotFreed(AddressOf(address), id);
}

void ForgetUsmAllocation(const void* address, uint64_t id) {
  ForgetShared(AddressOf(address), id);
  UsmMemoryService::Get().Freed(AddressOf(address), id);
}

bool FollowsUsmEventCallbacks() {
  return RecordingEnabled() && HostWritesOnly();
}

void UsmEventEnded() {
  auto& usm = UsmMemoryService::Get();
  if (usm.HasAllocations()) {
    usm.Waited();
  }
}

std::unique_ptr<Layer> CreateUsmMemoryLayer() {
  auto& usm = UsmMemoryService::Get();
  usm.SetDriver(RealDriver());
  // Copies take at most half the physical memory of the system.
  MEMORYSTATUSEX memory{};
  memory.dwLength = sizeof(memory);
  const size_t limit =
      GlobalMemoryStatusEx(&memory) != 0 ? static_cast<size_t>(memory.ullTotalPhys / 2) : SIZE_MAX;
  usm.SetHostWritesOnly(HostWritesOnly(), limit);
  return std::make_unique<UsmMemoryLayer>();
}

} // namespace gits::opencl
