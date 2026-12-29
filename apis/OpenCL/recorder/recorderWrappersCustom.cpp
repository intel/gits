// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// The wrappers that are written by hand. They are excluded from the generated
// recorderWrappersAuto.cpp - see CUSTOM_WRAPPER_COMMANDS in codegen/generator_recorder.py.
//
// clSetKernelArg takes the value of a kernel argument as bytes, whether it is a number, a
// struct, or the handle of a memory object or of a sampler. A stream holds an object by
// its key, so the wrapper has to tell an object from a value; see kernelArgKindService.h
// and UpdateKernelArgValue.
//
// clGetExtensionFunctionAddress and clGetExtensionFunctionAddressForPlatform: the real
// OpenCL library exports the core API and a few Khronos extensions; applications obtain
// every other function through these two commands. Unlike the generated wrappers, they do
// not return the real result unchanged: every call the application then made through the
// returned pointer would bypass the recorder.
//
// For a function the real library returned, the application gets the recorder's wrapper
// if the recorder has one. A function without a wrapper - one that no registry
// describes, or a command the generators leave out - is given to the application as
// the real library returned it, with a warning that GITS will not observe calls to it:
// reporting it as unavailable would change what the application does.
//
// The stream holds the lookup and the function the application got. The player repeats
// the lookup, so that the commands after it reach the function (see extensionFunctions.h).
//
// clEnqueueWriteImage: the memory the command reads takes as many bytes as the region of the
// image says, whose pixels have the size the driver reports for the image. It may also be an
// allocation the recorder keeps, which the stream holds by address (LocateAddress).
//
// clEnqueueMapBuffer, clEnqueueMapImage and clEnqueueUnmapMemObject: what the application
// writes to a mapped region reaches the driver through no command. The unmap of a region
// mapped for writing holds the region as the application left it, which the player copies to
// the region it mapped before it unmaps it; a region mapped for reading only is not written
// back.
//
// clEnqueueWriteImage and clEnqueueMapImage capture the mip level in the origin of a mipmapped
// 2D image array or 3D image, as the generated wrappers of the other commands on images do
// (ImageOriginCount).
//
// After a blocking call of clEnqueueMapBuffer, clEnqueueWriteImage, clEnqueueMapImage,
// clEnqueueSVMMemcpy, clEnqueueMemcpyINTEL or clEnqueueSVMMap, the wrapper records where the
// call returned, as the generated wrappers of blocking calls do (see WAITING_COMMANDS in
// codegen/generator_recorder.py).
//
// clSVMAlloc, clEnqueueSVMMap and clEnqueueSVMUnmap: the application reaches coarse-grained
// shared virtual memory through maps, recorded as those of memory objects. It writes to
// fine-grained shared virtual memory without a command, which the recorder keeps as shared
// memory of USM (see usmMemoryCapture.h); an unmap of it holds no data.
//
// clSVMAlloc, clSVMFree and clEnqueueSVMFree also keep the coarse-grained shared virtual memory
// that was allocated and not freed since (see svmService.h). A free forgets only the
// allocation that was at the address when it was called: once the driver freed the memory,
// another thread may get the address from clSVMAlloc. A free clEnqueueSVMFree queues forgets
// it when the command completed. clEnqueueSVMMemcpy copies to and
// from that memory and the memory of the host alike; the stream holds which of the two each
// address is in, and of memory of the host the command reads, the bytes it reads
// (LocateAddress). So do clCreateBuffer, clCreateBufferWithProperties and
// clCreateBufferWithPropertiesINTEL, of the memory a buffer uses or is filled from, as the
// generated wrappers do of the memory of reads, writes and images.
//
// clDeviceMemAllocINTEL, clHostMemAllocINTEL, clSharedMemAllocINTEL, clMemFreeINTEL and
// clMemBlockingFreeINTEL keep unified shared memory (USM) as clSVMAlloc and clSVMFree keep shared
// virtual memory. The host reaches device memory only through commands, such as
// clEnqueueMemcpyINTEL, which copies as clEnqueueSVMMemcpy does. It writes host and shared
// memory without a command, which the recorder zeroes when it is allocated, and of which it
// records what the host wrote before each command that reaches the memory: so do the copies,
// clEnqueueWriteImage and the buffers here (see usmMemoryCapture.h). A buffer may not use such
// memory.

#include "recorderWrappers.h"

#include "applicationCallback.h"
#include "captureManager.h"
#include "clDispatchAuto.h"
#include "clTypes.h"
#include "commandsAuto.h"
#include "extensionFunctions.h"
#include "handleArgumentUpdaters.h"
#include "hostMemoryCheck.h"
#include "hostPtrMemoryCapture.h"
#include "imageQuery.h"
#include "kernelArgKindService.h"
#include "log.h"
#include "svmService.h"
#include "usmMemoryCapture.h"
#include "usmMemoryService.h"

#include <windows.h>

#include <cstring>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace gits::opencl {

namespace {

// The wrapper of the intercepted command `name`, which the recorder has.
void* GetRecorderWrapper(const char* name) {
  void* wrapper = FindRecorderWrapper(name);
  if (wrapper == nullptr) {
    FatalRecorderError("recorder wrapper lookup", name);
  }
  return wrapper;
}

// The pointer to hand the application for the function `name`, which the real library
// returned as `realFunction` when asked for `platform`, or for no platform in particular
// if `platform` is null.
void* FunctionForApplication(const char* name, void* realFunction, cl_platform_id platform) {
  // If the real library does not have this function, report that faithfully.
  if (realFunction == nullptr || name == nullptr) {
    return nullptr;
  }
  switch (BindExtensionFunction(name, realFunction, platform)) {
  case ExtensionFunctionBinding::NotACommand:
    // Asked for no platform in particular, the real library chose the driver whose
    // function this is; the application gets that same function.
    WarnOnce("The OpenCL library provides a function that GITS has no wrapper for. It is "
             "passed to the application unmodified, and GITS will not observe calls to "
             "it: ",
             name);
    return realFunction;
  case ExtensionFunctionBinding::OtherFunctionInUse:
    WarnOnce("The OpenCL library returned a function other than the one already in use, "
             "for a command that takes no object to tell the two apart by. It is "
             "reported to the application as unavailable: ",
             name);
    return nullptr;
  case ExtensionFunctionBinding::DriverUnknown:
    WarnOnce("The OpenCL library returned a function when asked for no platform in "
             "particular, but no platform returns it when asked directly, so the driver "
             "it belongs to is unknown. It is reported to the application as unavailable: ",
             name);
    return nullptr;
  case ExtensionFunctionBinding::Bound:
    break;
  }
  return GetRecorderWrapper(name);
}

// Gives `command`, a lookup of an extension function, to the layers with the function
// `lookUp` returns for the application, and returns that function.
template <typename CommandT, typename LookUp>
void* RecordLookUp(CaptureManager& manager, CommandT& command, LookUp lookUp) {
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  void* function = lookUp();
  command.m_Return.Value = reinterpret_cast<uintptr_t>(function);
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  return function;
}

void* CL_API_CALL Wrapper_clGetExtensionFunctionAddress(const char* func_name) noexcept {
  return InvokeRecorderOrDie("clGetExtensionFunctionAddress", [&] {
    LogCommandName("clGetExtensionFunctionAddress");
    const auto lookUp = [&] {
      return FunctionForApplication(
          func_name,
          g_DispatchTable.clGetExtensionFunctionAddress.load(std::memory_order_acquire)(func_name),
          nullptr);
    };
    if (!CaptureActive()) {
      return lookUp();
    }
    CaptureManager& manager = CaptureManager::Get();
    const uint64_t key = manager.CreateCommandKey();
    clGetExtensionFunctionAddressCommand command(GetCurrentThreadId(), func_name);
    command.m_Key = key;
    return RecordLookUp(manager, command, lookUp);
  });
}

void* CL_API_CALL Wrapper_clGetExtensionFunctionAddressForPlatform(cl_platform_id platform,
                                                                   const char* func_name) noexcept {
  return InvokeRecorderOrDie("clGetExtensionFunctionAddressForPlatform", [&] {
    LogCommandName("clGetExtensionFunctionAddressForPlatform");
    const auto lookUp = [&] {
      return FunctionForApplication(func_name,
                                    g_DispatchTable.clGetExtensionFunctionAddressForPlatform.load(
                                        std::memory_order_acquire)(platform, func_name),
                                    platform);
    };
    if (!CaptureActive()) {
      return lookUp();
    }
    CaptureManager& manager = CaptureManager::Get();
    const uint64_t key = manager.CreateCommandKey();
    clGetExtensionFunctionAddressForPlatformCommand command(GetCurrentThreadId(), platform,
                                                            func_name);
    command.m_Key = key;
    UpdateHandle(manager, command.m_platform);
    return RecordLookUp(manager, command, lookUp);
  });
}

// What the driver says the argument `argIndex` of `kernel` takes, or nothing if it refuses
// the question: the kernel or the index is not valid then, and the driver refuses the
// command for the same reason.
std::optional<KernelArgKind> QueryKernelArgKind(cl_kernel kernel, cl_uint argIndex) {
  const auto getKernelArgInfo = g_DispatchTable.clGetKernelArgInfo.load(std::memory_order_acquire);
  cl_kernel_arg_address_qualifier address = 0;
  cl_kernel_arg_access_qualifier access = 0;
  // Room for the one name that matters, sampler_t, and for telling it from a longer one.
  char typeName[16] = {};
  cl_int result = getKernelArgInfo(kernel, argIndex, CL_KERNEL_ARG_ADDRESS_QUALIFIER,
                                   sizeof(address), &address, nullptr);
  if (result == CL_SUCCESS) {
    result = getKernelArgInfo(kernel, argIndex, CL_KERNEL_ARG_ACCESS_QUALIFIER, sizeof(access),
                              &access, nullptr);
  }
  if (result == CL_SUCCESS) {
    result = getKernelArgInfo(kernel, argIndex, CL_KERNEL_ARG_TYPE_NAME, sizeof(typeName) - 1,
                              typeName, nullptr);
    if (result == CL_INVALID_VALUE) {
      // The name does not fit, so it is not that of a sampler.
      typeName[0] = '\0';
      result = CL_SUCCESS;
    }
  }
  if (result == CL_KERNEL_ARG_INFO_NOT_AVAILABLE) {
    return KernelArgKind::Unknown;
  }
  if (result != CL_SUCCESS) {
    return std::nullopt;
  }
  return GetKernelArgKind(address, access, typeName);
}

// What the argument `argIndex` of `kernel` takes whose value is `arg`. Only a value of the
// size of a handle can be an object. The driver is asked once for each argument of a
// kernel whose references are counted.
KernelArgKind GetKernelArgKind(const HandleArgument<cl_kernel>& kernel,
                               cl_uint argIndex,
                               const KernelArgValueArgument& arg) {
  if (!arg.HasValue || arg.Data.size() != sizeof(void*)) {
    return KernelArgKind::Data;
  }
  auto& kinds = KernelArgKindService::Get();
  if (const std::optional<KernelArgKind> known = kinds.Find(kernel.Key, argIndex)) {
    return *known;
  }
  const std::optional<KernelArgKind> kind = QueryKernelArgKind(kernel.Value, argIndex);
  if (!kind) {
    return KernelArgKind::Data;
  }
  if (ReferenceCountService::Get().IsCounted(kernel.Key)) {
    kinds.Set(kernel.Key, argIndex, *kind);
  }
  if (*kind == KernelArgKind::Unknown) {
    WarnOnce("The OpenCL driver has no information about the arguments of a kernel "
             "(CL_KERNEL_ARG_INFO_NOT_AVAILABLE). For such a kernel a memory object or a "
             "sampler passed to clSetKernelArg is recognised by looking its handle up among "
             "the objects the recorder knows; a value that is not found is recorded as data.");
  }
  return *kind;
}

// The handle that the value of a kernel argument of the size of a handle holds.
template <typename T>
T KernelArgHandle(const KernelArgValueArgument& arg) {
  T handle = nullptr;
  std::memcpy(&handle, arg.Data.data(), sizeof(handle));
  return handle;
}

// Makes the value of a kernel argument the object with the key `key`.
void SetKernelArgObject(KernelArgValueArgument& arg,
                        KernelArgValueArgument::Content content,
                        GITSKey key) {
  arg.ContentType = content;
  arg.Key = key;
}

// Gives the value of a kernel argument that takes a memory object or a sampler the key of the
// object, before the driver is called. The value is taken for an object if it is the handle of
// a memory object or sampler that has a key, whichever of the two the argument takes: the
// driver refuses the other, and the replay passes it the object of the replay to refuse, not
// a handle of the process that recorded the stream. An object without a key gets none here:
// until the driver has accepted the command, the value may be anything.
void UpdateKernelArgValue(KernelArgKind kind, KernelArgValueArgument& arg) {
  using Content = KernelArgValueArgument::Content;
  if (kind == KernelArgKind::Data) {
    return;
  }
  auto& handleMap = HandleMapService::Get();
  const cl_mem memObject = KernelArgHandle<cl_mem>(arg);
  const GITSKey key = handleMap.TryGetKey(memObject);
  if (key != 0 || (memObject == nullptr && kind == KernelArgKind::MemObject)) {
    SetKernelArgObject(arg, Content::MemObject, key);
  } else if (const GITSKey samplerKey = handleMap.TryGetKey(KernelArgHandle<cl_sampler>(arg));
             samplerKey != 0) {
    SetKernelArgObject(arg, Content::Sampler, samplerKey);
  }
}

// Gives an object the driver accepted as the value of a kernel argument, and that had no
// key, its key: one whose creation was not observed.
void UpdateAcceptedKernelArgValue(CaptureManager& manager,
                                  KernelArgKind kind,
                                  KernelArgValueArgument& arg) {
  using Content = KernelArgValueArgument::Content;
  if (arg.ContentType != Content::Data) {
    return;
  }
  if (kind == KernelArgKind::MemObject) {
    SetKernelArgObject(arg, Content::MemObject,
                       GetHandleKey(manager, KernelArgHandle<cl_mem>(arg)));
  } else if (kind == KernelArgKind::Sampler) {
    SetKernelArgObject(arg, Content::Sampler,
                       GetHandleKey(manager, KernelArgHandle<cl_sampler>(arg)));
  }
}

cl_int CL_API_CALL Wrapper_clSetKernelArg(cl_kernel kernel,
                                          cl_uint arg_index,
                                          size_t arg_size,
                                          const void* arg_value) noexcept {
  return InvokeRecorderOrDie("clSetKernelArg", [&] {
    LogCommandName("clSetKernelArg");
    const auto realFunction = g_DispatchTable.clSetKernelArg.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(kernel, arg_index, arg_size, arg_value);
    }
    CaptureManager& manager = CaptureManager::Get();
    const uint64_t key = manager.CreateCommandKey();
    clSetKernelArgCommand command(GetCurrentThreadId(), kernel, arg_index, arg_size, arg_value);
    command.m_Key = key;
    UpdateHandle(manager, command.m_kernel);
    // Without keys an object in the value has no key to be recorded by, so the value stays
    // data and the driver is not asked what the argument takes.
    const KernelArgKind kind =
        manager.MapsHandles() ? GetKernelArgKind(command.m_kernel, arg_index, command.m_arg_value)
                              : KernelArgKind::Data;
    UpdateKernelArgValue(kind, command.m_arg_value);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    command.m_Return.Value = realFunction(kernel, arg_index, arg_size, arg_value);
    if (command.m_Return.Value == CL_SUCCESS) {
      UpdateAcceptedKernelArgValue(manager, kind, command.m_arg_value);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    return command.m_Return.Value;
  });
}

// The regions the application mapped and has not unmapped, by memory object and the address
// the map returned; a region of shared virtual memory, which no memory object holds, by its
// address and a null object. A driver may map several regions of an object at one address;
// the unmap of that address unmaps the most recent of them.
class MappedRegions {
public:
  struct Region {
    size_t Size{};
    bool Written{};
  };

  void Mapped(cl_mem memObject, const void* address, size_t size, cl_map_flags flags) {
    const std::lock_guard lock(m_Mutex);
    m_Regions[{memObject, address}].push_back(
        {size, (flags & (CL_MAP_WRITE | CL_MAP_WRITE_INVALIDATE_REGION)) != 0});
  }

  std::optional<Region> Find(cl_mem memObject, const void* address) {
    const std::lock_guard lock(m_Mutex);
    const auto found = m_Regions.find({memObject, address});
    if (found == m_Regions.end()) {
      return std::nullopt;
    }
    return found->second.back();
  }

  void Unmapped(cl_mem memObject, const void* address) {
    const std::lock_guard lock(m_Mutex);
    const auto found = m_Regions.find({memObject, address});
    if (found == m_Regions.end()) {
      return;
    }
    found->second.pop_back();
    if (found->second.empty()) {
      m_Regions.erase(found);
    }
  }

private:
  std::mutex m_Mutex;
  std::map<std::pair<cl_mem, const void*>, std::vector<Region>> m_Regions;
};

MappedRegions& GetMappedRegions() {
  static MappedRegions regions;
  return regions;
}

// What the application wrote to the region of `memObject` mapped at `address`, if it mapped
// the region for writing; a region of shared virtual memory has a null `memObject`. Read
// before the driver is called: once the unmap is enqueued, the driver may take the region
// back at any time.
void CaptureWrittenRegion(cl_mem memObject, void* address, MappedPointerArgument& arg) {
  const std::optional<MappedRegions::Region> region = GetMappedRegions().Find(memObject, address);
  if (region && region->Written) {
    const auto* bytes = static_cast<const uint8_t*>(address);
    arg.HasData = true;
    arg.Data.assign(bytes, bytes + region->Size);
  }
}

// The event an enqueue returns through `event`: a new object if the driver accepted the
// command, otherwise only whether the application passed a pointer for it.
void CaptureEvent(CaptureManager& manager,
                  HandleArrayArgument<cl_event>& arg,
                  cl_event* event,
                  bool accepted) {
  if (accepted) {
    arg.Capture(event, 1);
    UpdateOutputHandle(manager, arg);
  } else {
    arg.Capture(event, 0);
  }
}

void* CL_API_CALL Wrapper_clEnqueueMapBuffer(cl_command_queue command_queue,
                                             cl_mem buffer,
                                             cl_bool blocking_map,
                                             cl_map_flags map_flags,
                                             size_t offset,
                                             size_t size,
                                             cl_uint num_events_in_wait_list,
                                             const cl_event* event_wait_list,
                                             cl_event* event,
                                             cl_int* errcode_ret) noexcept {
  return InvokeRecorderOrDie("clEnqueueMapBuffer", [&] {
    LogCommandName("clEnqueueMapBuffer");
    const auto realFunction = g_DispatchTable.clEnqueueMapBuffer.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(command_queue, buffer, blocking_map, map_flags, offset, size,
                          num_events_in_wait_list, event_wait_list, event, errcode_ret);
    }
    CaptureManager& manager = CaptureManager::Get();
    CaptureHostPtrOf("clEnqueueMapBuffer", command_queue, buffer);
    const uint64_t key = manager.CreateCommandKey();
    clEnqueueMapBufferCommand command(GetCurrentThreadId(), command_queue, buffer, blocking_map,
                                      map_flags, offset, size, num_events_in_wait_list,
                                      event_wait_list);
    command.m_Key = key;
    UpdateHandle(manager, command.m_command_queue);
    UpdateHandle(manager, command.m_buffer);
    UpdateHandle(manager, command.m_event_wait_list);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    void* mapped = realFunction(command_queue, buffer, blocking_map, map_flags, offset, size,
                                num_events_in_wait_list, event_wait_list, event, errcode_ret);
    command.m_Return.Value = reinterpret_cast<uintptr_t>(mapped);
    command.m_errcode_ret.Capture(errcode_ret, 1);
    CaptureEvent(manager, command.m_event, event, mapped != nullptr);
    if (mapped != nullptr) {
      GetMappedRegions().Mapped(buffer, mapped, size, map_flags);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    if (blocking_map != CL_FALSE) {
      manager.RecordBlockingCallReturned(command);
    }
    return mapped;
  });
}

// The bytes of the region of `image` that a command reads or maps, or 0 if the driver does not
// know the image or the region is empty. The pitches are those of the memory of the host.
size_t ImageRegionBytes(cl_mem image, const size_t* region, size_t rowPitch, size_t slicePitch) {
  ImageProperties properties;
  if (region == nullptr || !QueryImageProperties(image, properties)) {
    return 0;
  }
  return ImageEnqueueExtent(properties.ElementSize, properties.Type, region, rowPitch, slicePitch);
}

cl_int CL_API_CALL Wrapper_clEnqueueWriteImage(cl_command_queue command_queue,
                                               cl_mem image,
                                               cl_bool blocking_write,
                                               const size_t* origin,
                                               const size_t* region,
                                               size_t input_row_pitch,
                                               size_t input_slice_pitch,
                                               const void* ptr,
                                               cl_uint num_events_in_wait_list,
                                               const cl_event* event_wait_list,
                                               cl_event* event) noexcept {
  return InvokeRecorderOrDie("clEnqueueWriteImage", [&] {
    LogCommandName("clEnqueueWriteImage");
    const auto realFunction = g_DispatchTable.clEnqueueWriteImage.load(std::memory_order_acquire);
    if (!CaptureActive() || !CheckHostMemory("clEnqueueWriteImage", "ptr", command_queue, ptr)) {
      return realFunction(command_queue, image, blocking_write, origin, region, input_row_pitch,
                          input_slice_pitch, ptr, num_events_in_wait_list, event_wait_list, event);
    }
    CaptureManager& manager = CaptureManager::Get();
    const UsmReservation usmReservation = CaptureUsmAt(ptr);
    CaptureHostPtrOf("clEnqueueWriteImage", command_queue, image);
    const uint64_t key = manager.CreateCommandKey();
    clEnqueueWriteImageCommand command(GetCurrentThreadId(), command_queue, image, blocking_write,
                                       origin, region, input_row_pitch, input_slice_pitch, ptr,
                                       num_events_in_wait_list, event_wait_list);
    command.m_Key = key;
    LocateAddress(
        command.m_ptr, ptr,
        ptr != nullptr ? ImageRegionBytes(image, region, input_row_pitch, input_slice_pitch) : 0);
    UpdateHandle(manager, command.m_command_queue);
    UpdateHandle(manager, command.m_image);
    command.m_origin.Capture(origin, ImageOriginCount(image));
    UpdateHandle(manager, command.m_event_wait_list);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    command.m_Return.Value =
        realFunction(command_queue, image, blocking_write, origin, region, input_row_pitch,
                     input_slice_pitch, ptr, num_events_in_wait_list, event_wait_list, event);
    CaptureEvent(manager, command.m_event, event, command.m_Return.Value == CL_SUCCESS);
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    if (blocking_write != CL_FALSE) {
      manager.RecordBlockingCallReturned(command);
    }
    return command.m_Return.Value;
  });
}

void* CL_API_CALL Wrapper_clEnqueueMapImage(cl_command_queue command_queue,
                                            cl_mem image,
                                            cl_bool blocking_map,
                                            cl_map_flags map_flags,
                                            const size_t* origin,
                                            const size_t* region,
                                            size_t* image_row_pitch,
                                            size_t* image_slice_pitch,
                                            cl_uint num_events_in_wait_list,
                                            const cl_event* event_wait_list,
                                            cl_event* event,
                                            cl_int* errcode_ret) noexcept {
  return InvokeRecorderOrDie("clEnqueueMapImage", [&] {
    LogCommandName("clEnqueueMapImage");
    const auto realFunction = g_DispatchTable.clEnqueueMapImage.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(command_queue, image, blocking_map, map_flags, origin, region,
                          image_row_pitch, image_slice_pitch, num_events_in_wait_list,
                          event_wait_list, event, errcode_ret);
    }
    CaptureManager& manager = CaptureManager::Get();
    CaptureHostPtrOf("clEnqueueMapImage", command_queue, image);
    const uint64_t key = manager.CreateCommandKey();
    clEnqueueMapImageCommand command(GetCurrentThreadId(), command_queue, image, blocking_map,
                                     map_flags, origin, region, num_events_in_wait_list,
                                     event_wait_list);
    command.m_Key = key;
    UpdateHandle(manager, command.m_command_queue);
    UpdateHandle(manager, command.m_image);
    command.m_origin.Capture(origin, ImageOriginCount(image));
    UpdateHandle(manager, command.m_event_wait_list);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    void* mapped = realFunction(command_queue, image, blocking_map, map_flags, origin, region,
                                image_row_pitch, image_slice_pitch, num_events_in_wait_list,
                                event_wait_list, event, errcode_ret);
    command.m_Return.Value = reinterpret_cast<uintptr_t>(mapped);
    command.m_errcode_ret.Capture(errcode_ret, 1);
    CaptureEvent(manager, command.m_event, event, mapped != nullptr);
    if (mapped != nullptr) {
      command.m_image_row_pitch.Capture(image_row_pitch, 1);
      command.m_image_slice_pitch.Capture(image_slice_pitch, 1);
      // The pitches the driver returned are those of the mapped memory. The driver need not
      // write the slice pitch for an image that has no slices.
      const size_t rowPitch = image_row_pitch != nullptr ? *image_row_pitch : 0;
      const size_t slicePitch = image_slice_pitch != nullptr ? *image_slice_pitch : 0;
      const size_t bytes = ImageRegionBytes(image, region, rowPitch, slicePitch);
      GetMappedRegions().Mapped(image, mapped, bytes, map_flags);
    } else {
      command.m_image_row_pitch.Capture(image_row_pitch, 0);
      command.m_image_slice_pitch.Capture(image_slice_pitch, 0);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    if (blocking_map != CL_FALSE) {
      manager.RecordBlockingCallReturned(command);
    }
    return mapped;
  });
}

cl_int CL_API_CALL Wrapper_clEnqueueUnmapMemObject(cl_command_queue command_queue,
                                                   cl_mem memobj,
                                                   void* mapped_ptr,
                                                   cl_uint num_events_in_wait_list,
                                                   const cl_event* event_wait_list,
                                                   cl_event* event) noexcept {
  return InvokeRecorderOrDie("clEnqueueUnmapMemObject", [&] {
    LogCommandName("clEnqueueUnmapMemObject");
    const auto realFunction =
        g_DispatchTable.clEnqueueUnmapMemObject.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(command_queue, memobj, mapped_ptr, num_events_in_wait_list,
                          event_wait_list, event);
    }
    CaptureManager& manager = CaptureManager::Get();
    CheckHostPtrOf("clEnqueueUnmapMemObject", command_queue, memobj);
    const uint64_t key = manager.CreateCommandKey();
    clEnqueueUnmapMemObjectCommand command(GetCurrentThreadId(), command_queue, memobj, mapped_ptr,
                                           num_events_in_wait_list, event_wait_list);
    command.m_Key = key;
    UpdateHandle(manager, command.m_command_queue);
    UpdateHandle(manager, command.m_memobj);
    UpdateHandle(manager, command.m_event_wait_list);
    CaptureWrittenRegion(memobj, mapped_ptr, command.m_mapped_ptr);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    command.m_Return.Value = realFunction(command_queue, memobj, mapped_ptr,
                                          num_events_in_wait_list, event_wait_list, event);
    CaptureEvent(manager, command.m_event, event, command.m_Return.Value == CL_SUCCESS);
    if (command.m_Return.Value == CL_SUCCESS) {
      GetMappedRegions().Unmapped(memobj, mapped_ptr);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    return command.m_Return.Value;
  });
}

void* CL_API_CALL Wrapper_clSVMAlloc(cl_context context,
                                     cl_svm_mem_flags flags,
                                     size_t size,
                                     cl_uint alignment) noexcept {
  return InvokeRecorderOrDie("clSVMAlloc", [&] {
    LogCommandName("clSVMAlloc");
    const auto realFunction = g_DispatchTable.clSVMAlloc.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(context, flags, size, alignment);
    }
    CheckSvmAllocation(flags);
    CaptureManager& manager = CaptureManager::Get();
    clSVMAllocCommand command(GetCurrentThreadId(), context, flags, size, alignment);
    UpdateHandle(manager, command.m_context);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    void* allocated = realFunction(context, flags, size, alignment);
    // The allocation takes its place in the stream where it returned, after the free of memory
    // at the same address that another thread made meanwhile; the layers before the call see no
    // key.
    command.m_Key = manager.CreateCommandKey();
    command.m_Return.Value = reinterpret_cast<uintptr_t>(allocated);
    if (allocated != nullptr) {
      KeepSvmAllocation(context, allocated, size, flags);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    return allocated;
  });
}

void CL_API_CALL Wrapper_clSVMFree(cl_context context, void* svm_pointer) noexcept {
  return InvokeRecorderOrDie("clSVMFree", [&] {
    LogCommandName("clSVMFree");
    const auto realFunction = g_DispatchTable.clSVMFree.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(context, svm_pointer);
    }
    CaptureManager& manager = CaptureManager::Get();
    const uint64_t key = manager.CreateCommandKey();
    clSVMFreeCommand command(GetCurrentThreadId(), context, svm_pointer);
    command.m_Key = key;
    UpdateHandle(manager, command.m_context);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    auto& svm = SvmService::Get();
    const uint64_t allocation = svm.AllocationAt(command.m_svm_pointer.Value);
    // The free cannot fail, and the memory is gone once it returns.
    ForgetUsmAllocation(svm_pointer, UsmFreeing(svm_pointer));
    realFunction(context, svm_pointer);
    svm.Freed(command.m_svm_pointer.Value, allocation);
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  });
}

// Given a callback, the application frees the memory in it.
cl_int CL_API_CALL Wrapper_clEnqueueSVMFree(
    cl_command_queue command_queue,
    cl_uint num_svm_pointers,
    void* svm_pointers[],
    void(CL_CALLBACK* pfn_free_func)(cl_command_queue, cl_uint, void*[], void*),
    void* user_data,
    cl_uint num_events_in_wait_list,
    const cl_event* event_wait_list,
    cl_event* event) noexcept {
  return InvokeRecorderOrDie("clEnqueueSVMFree", [&] {
    LogCommandName("clEnqueueSVMFree");
    const auto realFunction = g_DispatchTable.clEnqueueSVMFree.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(command_queue, num_svm_pointers, svm_pointers, pfn_free_func, user_data,
                          num_events_in_wait_list, event_wait_list, event);
    }
    CaptureManager& manager = CaptureManager::Get();
    const uint64_t key = manager.CreateCommandKey();
    clEnqueueSVMFreeCommand command(GetCurrentThreadId(), command_queue, num_svm_pointers,
                                    svm_pointers, pfn_free_func, user_data, num_events_in_wait_list,
                                    event_wait_list);
    command.m_Key = key;
    UpdateHandle(manager, command.m_command_queue);
    UpdateHandle(manager, command.m_event_wait_list);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    auto& svm = SvmService::Get();
    SvmService::Allocations allocations;
    SvmService::Allocations hostWritten;
    for (const uint64_t address : command.m_svm_pointers.Value) {
      allocations.emplace_back(address, svm.AllocationAt(address));
      if (pfn_free_func == nullptr) {
        hostWritten.emplace_back(address, UsmFreeing(reinterpret_cast<void*>(address)));
      }
    }
    // Without a callback the driver frees the memory when the command completed, which its
    // event tells; the recorder makes one where the application asks for none.
    cl_event completion = nullptr;
    cl_event* completionEvent = event != nullptr || pfn_free_func != nullptr ? event : &completion;
    ApplicationCallback applicationCallback(pfn_free_func, user_data, CallbackCalls::Once,
                                            FollowsApplicationCallbacks());
    command.m_Return.Value = realFunction(
        command_queue, num_svm_pointers, svm_pointers, applicationCallback.Callback(),
        applicationCallback.UserData(), num_events_in_wait_list, event_wait_list, completionEvent);
    const bool succeeded = command.m_Return.Value == CL_SUCCESS;
    applicationCallback.Taken(succeeded);
    CaptureEvent(manager, command.m_event, event, succeeded);
    if (succeeded) {
      // The application writes no memory it gave to the free.
      for (const auto& [address, id] : hostWritten) {
        ForgetUsmAllocation(reinterpret_cast<void*>(address), id);
      }
      if (pfn_free_func == nullptr) {
        svm.FreedWhenComplete(g_DispatchTable.clSetEventCallback.load(std::memory_order_acquire),
                              *completionEvent, std::move(allocations));
      }
    } else {
      for (const auto& [address, id] : hostWritten) {
        UsmNotFreed(reinterpret_cast<void*>(address), id);
      }
    }
    if (completion != nullptr) {
      g_DispatchTable.clReleaseEvent.load(std::memory_order_acquire)(completion);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    return command.m_Return.Value;
  });
}

// The bytes of its memory that a command creating a buffer reads.
size_t BufferBytesRead(cl_mem_flags flags, size_t size) {
  return (flags & (CL_MEM_USE_HOST_PTR | CL_MEM_COPY_HOST_PTR)) != 0 ? size : 0;
}

// clEnqueueSVMMemcpy and clEnqueueMemcpyINTEL, `name`, which take the same arguments. The
// memory of the host the command reads is read before the driver is called, as that of a write
// to a buffer.
template <typename CommandT, typename RealFunction>
cl_int RecordCopy(const char* name,
                  RealFunction realFunction,
                  cl_command_queue command_queue,
                  cl_bool blocking,
                  void* dst_ptr,
                  const void* src_ptr,
                  size_t size,
                  cl_uint num_events_in_wait_list,
                  const cl_event* event_wait_list,
                  cl_event* event) {
  if (!CaptureActive() || !CheckHostMemory(name, "src_ptr", command_queue, src_ptr)) {
    return realFunction(command_queue, blocking, dst_ptr, src_ptr, size, num_events_in_wait_list,
                        event_wait_list, event);
  }
  CaptureManager& manager = CaptureManager::Get();
  const UsmReservation usmReservation = CaptureUsmOfCopy(dst_ptr, src_ptr);
  const uint64_t key = manager.CreateCommandKey();
  CommandT command(GetCurrentThreadId(), command_queue, blocking, dst_ptr, src_ptr, size,
                   num_events_in_wait_list, event_wait_list);
  command.m_Key = key;
  LocateAddress(command.m_dst_ptr, dst_ptr, 0);
  LocateAddress(command.m_src_ptr, src_ptr, size);
  UpdateHandle(manager, command.m_command_queue);
  UpdateHandle(manager, command.m_event_wait_list);
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  command.m_Return.Value = realFunction(command_queue, blocking, dst_ptr, src_ptr, size,
                                        num_events_in_wait_list, event_wait_list, event);
  CaptureEvent(manager, command.m_event, event, command.m_Return.Value == CL_SUCCESS);
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  if (blocking != CL_FALSE) {
    manager.RecordBlockingCallReturned(command);
  }
  return command.m_Return.Value;
}

cl_int CL_API_CALL Wrapper_clEnqueueSVMMemcpy(cl_command_queue command_queue,
                                              cl_bool blocking_copy,
                                              void* dst_ptr,
                                              const void* src_ptr,
                                              size_t size,
                                              cl_uint num_events_in_wait_list,
                                              const cl_event* event_wait_list,
                                              cl_event* event) noexcept {
  return InvokeRecorderOrDie("clEnqueueSVMMemcpy", [&] {
    LogCommandName("clEnqueueSVMMemcpy");
    return RecordCopy<clEnqueueSVMMemcpyCommand>(
        "clEnqueueSVMMemcpy", g_DispatchTable.clEnqueueSVMMemcpy.load(std::memory_order_acquire),
        command_queue, blocking_copy, dst_ptr, src_ptr, size, num_events_in_wait_list,
        event_wait_list, event);
  });
}

cl_int CL_API_CALL Wrapper_clEnqueueMemcpyINTEL(cl_command_queue command_queue,
                                                cl_bool blocking,
                                                void* dst_ptr,
                                                const void* src_ptr,
                                                size_t size,
                                                cl_uint num_events_in_wait_list,
                                                const cl_event* event_wait_list,
                                                cl_event* event) noexcept {
  return InvokeRecorderOrDie("clEnqueueMemcpyINTEL", [&] {
    LogCommandName("clEnqueueMemcpyINTEL");
    return RecordCopy<clEnqueueMemcpyINTELCommand>(
        "clEnqueueMemcpyINTEL",
        g_DispatchTable.clEnqueueMemcpyINTEL.load(std::memory_order_acquire), command_queue,
        blocking, dst_ptr, src_ptr, size, num_events_in_wait_list, event_wait_list, event);
  });
}

cl_mem CL_API_CALL Wrapper_clCreateBuffer(cl_context context,
                                          cl_mem_flags flags,
                                          size_t size,
                                          void* host_ptr,
                                          cl_int* errcode_ret) noexcept {
  return InvokeRecorderOrDie("clCreateBuffer", [&] {
    LogCommandName("clCreateBuffer");
    const auto realFunction = g_DispatchTable.clCreateBuffer.load(std::memory_order_acquire);
    const size_t bytesRead = BufferBytesRead(flags, size);
    if (!CaptureActive() ||
        (bytesRead != 0 && !CheckHostMemory("clCreateBuffer", "host_ptr", context, host_ptr))) {
      return realFunction(context, flags, size, host_ptr, errcode_ret);
    }
    CaptureManager& manager = CaptureManager::Get();
    CaptureUsmOfMemObject("clCreateBuffer", flags, host_ptr);
    const uint64_t key = manager.CreateCommandKey();
    clCreateBufferCommand command(GetCurrentThreadId(), context, flags, size, host_ptr);
    command.m_Key = key;
    LocateAddress(command.m_host_ptr, host_ptr, bytesRead);
    UpdateHandle(manager, command.m_context);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    command.m_Return.Value = realFunction(context, flags, size, host_ptr, errcode_ret);
    command.m_errcode_ret.Capture(errcode_ret, 1);
    UpdateOutputHandle(manager, command.m_Return);
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    return command.m_Return.Value;
  });
}

// clCreateBufferWithProperties and clCreateBufferWithPropertiesINTEL, `name`, which take the
// same arguments. `effectiveFlags` are the flags the buffer gets, which tell whether the
// command reads the memory of the host.
template <typename CommandT, typename RealFunction>
cl_mem RecordBufferWithProperties(const char* name,
                                  RealFunction realFunction,
                                  cl_mem_flags effectiveFlags,
                                  cl_context context,
                                  const cl_mem_properties* properties,
                                  cl_mem_flags flags,
                                  size_t size,
                                  void* host_ptr,
                                  cl_int* errcode_ret) {
  const size_t bytesRead = BufferBytesRead(effectiveFlags, size);
  if (!CaptureActive() ||
      (bytesRead != 0 && !CheckHostMemory(name, "host_ptr", context, host_ptr))) {
    return realFunction(context, properties, flags, size, host_ptr, errcode_ret);
  }
  CaptureManager& manager = CaptureManager::Get();
  CaptureUsmOfMemObject(name, effectiveFlags, host_ptr);
  const uint64_t key = manager.CreateCommandKey();
  CommandT command(GetCurrentThreadId(), context, properties, flags, size, host_ptr);
  command.m_Key = key;
  LocateAddress(command.m_host_ptr, host_ptr, bytesRead);
  UpdateHandle(manager, command.m_context);
  UpdateHandle(manager, command.m_properties);
  UpdateExportKeys(command.m_properties, key);
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  command.m_Return.Value = realFunction(context, properties, flags, size, host_ptr, errcode_ret);
  RefuseUnexportedHandles(name, "properties", command.m_properties,
                          command.m_Return.Value != nullptr);
  command.m_errcode_ret.Capture(errcode_ret, 1);
  UpdateOutputHandle(manager, command.m_Return);
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  return command.m_Return.Value;
}

cl_mem CL_API_CALL Wrapper_clCreateBufferWithProperties(cl_context context,
                                                        const cl_mem_properties* properties,
                                                        cl_mem_flags flags,
                                                        size_t size,
                                                        void* host_ptr,
                                                        cl_int* errcode_ret) noexcept {
  return InvokeRecorderOrDie("clCreateBufferWithProperties", [&] {
    LogCommandName("clCreateBufferWithProperties");
    return RecordBufferWithProperties<clCreateBufferWithPropertiesCommand>(
        "clCreateBufferWithProperties",
        g_DispatchTable.clCreateBufferWithProperties.load(std::memory_order_acquire), flags,
        context, properties, flags, size, host_ptr, errcode_ret);
  });
}

cl_mem CL_API_CALL
Wrapper_clCreateBufferWithPropertiesINTEL(cl_context context,
                                          const cl_mem_properties_intel* properties,
                                          cl_mem_flags flags,
                                          size_t size,
                                          void* host_ptr,
                                          cl_int* errcode_ret) noexcept {
  return InvokeRecorderOrDie("clCreateBufferWithPropertiesINTEL", [&] {
    LogCommandName("clCreateBufferWithPropertiesINTEL");
    return RecordBufferWithProperties<clCreateBufferWithPropertiesINTELCommand>(
        "clCreateBufferWithPropertiesINTEL",
        g_DispatchTable.clCreateBufferWithPropertiesINTEL.load(std::memory_order_acquire),
        IntelMemFlags(flags, properties), context, properties, flags, size, host_ptr, errcode_ret);
  });
}

cl_int CL_API_CALL Wrapper_clEnqueueSVMMap(cl_command_queue command_queue,
                                           cl_bool blocking_map,
                                           cl_map_flags flags,
                                           void* svm_ptr,
                                           size_t size,
                                           cl_uint num_events_in_wait_list,
                                           const cl_event* event_wait_list,
                                           cl_event* event) noexcept {
  return InvokeRecorderOrDie("clEnqueueSVMMap", [&] {
    LogCommandName("clEnqueueSVMMap");
    const auto realFunction = g_DispatchTable.clEnqueueSVMMap.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(command_queue, blocking_map, flags, svm_ptr, size,
                          num_events_in_wait_list, event_wait_list, event);
    }
    CaptureManager& manager = CaptureManager::Get();
    const uint64_t key = manager.CreateCommandKey();
    clEnqueueSVMMapCommand command(GetCurrentThreadId(), command_queue, blocking_map, flags,
                                   svm_ptr, size, num_events_in_wait_list, event_wait_list);
    command.m_Key = key;
    CheckSystemSvmPointer("clEnqueueSVMMap", command_queue, svm_ptr);
    UpdateHandle(manager, command.m_command_queue);
    UpdateHandle(manager, command.m_event_wait_list);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    command.m_Return.Value = realFunction(command_queue, blocking_map, flags, svm_ptr, size,
                                          num_events_in_wait_list, event_wait_list, event);
    CaptureEvent(manager, command.m_event, event, command.m_Return.Value == CL_SUCCESS);
    if (command.m_Return.Value == CL_SUCCESS) {
      GetMappedRegions().Mapped(nullptr, svm_ptr, size, flags);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    if (blocking_map != CL_FALSE) {
      manager.RecordBlockingCallReturned(command);
    }
    return command.m_Return.Value;
  });
}

cl_int CL_API_CALL Wrapper_clEnqueueSVMUnmap(cl_command_queue command_queue,
                                             void* svm_ptr,
                                             cl_uint num_events_in_wait_list,
                                             const cl_event* event_wait_list,
                                             cl_event* event) noexcept {
  return InvokeRecorderOrDie("clEnqueueSVMUnmap", [&] {
    LogCommandName("clEnqueueSVMUnmap");
    const auto realFunction = g_DispatchTable.clEnqueueSVMUnmap.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(command_queue, svm_ptr, num_events_in_wait_list, event_wait_list, event);
    }
    CaptureManager& manager = CaptureManager::Get();
    const uint64_t key = manager.CreateCommandKey();
    clEnqueueSVMUnmapCommand command(GetCurrentThreadId(), command_queue, svm_ptr,
                                     num_events_in_wait_list, event_wait_list);
    command.m_Key = key;
    CheckSystemSvmPointer("clEnqueueSVMUnmap", command_queue, svm_ptr);
    UpdateHandle(manager, command.m_command_queue);
    UpdateHandle(manager, command.m_event_wait_list);
    if (!KeepsHostWritesAt(svm_ptr)) {
      CaptureWrittenRegion(nullptr, svm_ptr, command.m_svm_ptr);
    }
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    command.m_Return.Value =
        realFunction(command_queue, svm_ptr, num_events_in_wait_list, event_wait_list, event);
    CaptureEvent(manager, command.m_event, event, command.m_Return.Value == CL_SUCCESS);
    if (command.m_Return.Value == CL_SUCCESS) {
      GetMappedRegions().Unmapped(nullptr, svm_ptr);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    return command.m_Return.Value;
  });
}

// clDeviceMemAllocINTEL, clHostMemAllocINTEL and clSharedMemAllocINTEL, whose command `command`
// named `name` of `context` and `device` (null for host memory) allocates `size` bytes of memory
// of the type `type`; `allocate` calls the driver. The handles of the command have their keys.
// The command takes its place in the stream where it returned, after the free of memory at the
// same address that another thread made meanwhile; the layers before the call see no key.
template <typename CommandT, typename Allocate>
void* RecordUsmAlloc(CaptureManager& manager,
                     const char* name,
                     CommandT& command,
                     cl_context context,
                     cl_device_id device,
                     size_t size,
                     cl_int* errcode_ret,
                     cl_unified_shared_memory_type_intel type,
                     Allocate allocate) {
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  void* allocated = allocate();
  command.m_Key = manager.CreateCommandKey();
  UpdateExportKeys(command.m_properties, command.m_Key);
  RefuseUnexportedHandles(name, "properties", command.m_properties, allocated != nullptr);
  command.m_Return.Value = reinterpret_cast<uintptr_t>(allocated);
  command.m_errcode_ret.Capture(errcode_ret, 1);
  if (allocated != nullptr) {
    KeepUsmAllocation(context, device, allocated, size, type);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  return allocated;
}

void* CL_API_CALL Wrapper_clDeviceMemAllocINTEL(cl_context context,
                                                cl_device_id device,
                                                const cl_mem_properties_intel* properties,
                                                size_t size,
                                                cl_uint alignment,
                                                cl_int* errcode_ret) noexcept {
  return InvokeRecorderOrDie("clDeviceMemAllocINTEL", [&] {
    LogCommandName("clDeviceMemAllocINTEL");
    const auto realFunction = g_DispatchTable.clDeviceMemAllocINTEL.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(context, device, properties, size, alignment, errcode_ret);
    }
    CaptureManager& manager = CaptureManager::Get();
    clDeviceMemAllocINTELCommand command(GetCurrentThreadId(), context, device, properties, size,
                                         alignment);
    UpdateHandle(manager, command.m_context);
    UpdateHandle(manager, command.m_device);
    UpdateHandle(manager, command.m_properties);
    return RecordUsmAlloc(
        manager, "clDeviceMemAllocINTEL", command, context, device, size, errcode_ret,
        CL_MEM_TYPE_DEVICE_INTEL,
        [&] { return realFunction(context, device, properties, size, alignment, errcode_ret); });
  });
}

void* CL_API_CALL Wrapper_clHostMemAllocINTEL(cl_context context,
                                              const cl_mem_properties_intel* properties,
                                              size_t size,
                                              cl_uint alignment,
                                              cl_int* errcode_ret) noexcept {
  return InvokeRecorderOrDie("clHostMemAllocINTEL", [&] {
    LogCommandName("clHostMemAllocINTEL");
    const auto realFunction = g_DispatchTable.clHostMemAllocINTEL.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(context, properties, size, alignment, errcode_ret);
    }
    CaptureManager& manager = CaptureManager::Get();
    clHostMemAllocINTELCommand command(GetCurrentThreadId(), context, properties, size, alignment);
    UpdateHandle(manager, command.m_context);
    UpdateHandle(manager, command.m_properties);
    return RecordUsmAlloc(manager, "clHostMemAllocINTEL", command, context, nullptr, size,
                          errcode_ret, CL_MEM_TYPE_HOST_INTEL, [&] {
                            return realFunction(context, properties, size, alignment, errcode_ret);
                          });
  });
}

void* CL_API_CALL Wrapper_clSharedMemAllocINTEL(cl_context context,
                                                cl_device_id device,
                                                const cl_mem_properties_intel* properties,
                                                size_t size,
                                                cl_uint alignment,
                                                cl_int* errcode_ret) noexcept {
  return InvokeRecorderOrDie("clSharedMemAllocINTEL", [&] {
    LogCommandName("clSharedMemAllocINTEL");
    const auto realFunction = g_DispatchTable.clSharedMemAllocINTEL.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(context, device, properties, size, alignment, errcode_ret);
    }
    CaptureManager& manager = CaptureManager::Get();
    clSharedMemAllocINTELCommand command(GetCurrentThreadId(), context, device, properties, size,
                                         alignment);
    UpdateHandle(manager, command.m_context);
    UpdateHandle(manager, command.m_device);
    UpdateHandle(manager, command.m_properties);
    return RecordUsmAlloc(
        manager, "clSharedMemAllocINTEL", command, context, device, size, errcode_ret,
        CL_MEM_TYPE_SHARED_INTEL,
        [&] { return realFunction(context, device, properties, size, alignment, errcode_ret); });
  });
}

// clMemFreeINTEL, and clMemBlockingFreeINTEL if `blocking`. The blocking free waits for the
// commands that use the memory, which may wait for a command another thread makes meanwhile, so
// it takes its place in the stream where it returned, as the commands of WAITING_COMMANDS in
// codegen/generator_recorder.py; the layers before the call see no key then.
template <typename CommandT, typename RealFunction>
cl_int RecordUsmFree(RealFunction realFunction, bool blocking, cl_context context, void* ptr) {
  if (!CaptureActive()) {
    return realFunction(context, ptr);
  }
  CaptureManager& manager = CaptureManager::Get();
  CommandT command(GetCurrentThreadId(), context, ptr);
  if (!blocking) {
    command.m_Key = manager.CreateCommandKey();
  }
  UpdateHandle(manager, command.m_context);
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  auto& svm = SvmService::Get();
  const uint64_t allocation = svm.AllocationAt(command.m_ptr.Value);
  const uint64_t usmAllocation = UsmFreeing(ptr);
  command.m_Return.Value = realFunction(context, ptr);
  if (blocking) {
    command.m_Key = manager.CreateCommandKey();
  }
  if (command.m_Return.Value == CL_SUCCESS) {
    svm.Freed(command.m_ptr.Value, allocation);
    ForgetUsmAllocation(ptr, usmAllocation);
  } else {
    UsmNotFreed(ptr, usmAllocation);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
  return command.m_Return.Value;
}

cl_int CL_API_CALL Wrapper_clMemFreeINTEL(cl_context context, void* ptr) noexcept {
  return InvokeRecorderOrDie("clMemFreeINTEL", [&] {
    LogCommandName("clMemFreeINTEL");
    return RecordUsmFree<clMemFreeINTELCommand>(
        g_DispatchTable.clMemFreeINTEL.load(std::memory_order_acquire), false, context, ptr);
  });
}

cl_int CL_API_CALL Wrapper_clMemBlockingFreeINTEL(cl_context context, void* ptr) noexcept {
  return InvokeRecorderOrDie("clMemBlockingFreeINTEL", [&] {
    LogCommandName("clMemBlockingFreeINTEL");
    return RecordUsmFree<clMemBlockingFreeINTELCommand>(
        g_DispatchTable.clMemBlockingFreeINTEL.load(std::memory_order_acquire), true, context, ptr);
  });
}

// The application's callback of an event, which the recorder's callback calls.
struct EventCallback {
  void(CL_CALLBACK* Notify)(cl_event, cl_int, void*){};
  void* UserData{};
};

void CL_CALLBACK RecorderEventCallback(cl_event event, cl_int status, void* userData) {
  const std::unique_ptr<EventCallback> callback(static_cast<EventCallback*>(userData));
  const UsmMemoryService::CallbackScope scope;
  if (status <= CL_COMPLETE && FollowsUsmEventCallbacks()) {
    try {
      UsmEventEnded();
    } catch (const std::exception& exception) {
      FatalRecorderError("clSetEventCallback", exception.what());
    }
  }
  callback->Notify(event, status, callback->UserData);
}

// The command records the application's callback; with FollowsApplicationCallbacks, the driver
// calls the recorder's, which calls it in a UsmMemoryService::CallbackScope, after UsmEventEnded
// with FollowsUsmEventCallbacks.
cl_int CL_API_CALL Wrapper_clSetEventCallback(cl_event event,
                                              cl_int command_exec_callback_type,
                                              void(CL_CALLBACK* pfn_notify)(cl_event,
                                                                            cl_int,
                                                                            void*),
                                              void* user_data) noexcept {
  return InvokeRecorderOrDie("clSetEventCallback", [&] {
    LogCommandName("clSetEventCallback");
    const auto realFunction = g_DispatchTable.clSetEventCallback.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(event, command_exec_callback_type, pfn_notify, user_data);
    }
    CaptureManager& manager = CaptureManager::Get();
    const uint64_t key = manager.CreateCommandKey();
    clSetEventCallbackCommand command(GetCurrentThreadId(), event, command_exec_callback_type,
                                      pfn_notify, user_data);
    command.m_Key = key;
    UpdateHandle(manager, command.m_event);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    if (pfn_notify != nullptr && FollowsApplicationCallbacks()) {
      auto callback = std::make_unique<EventCallback>(EventCallback{pfn_notify, user_data});
      command.m_Return.Value =
          realFunction(event, command_exec_callback_type, &RecorderEventCallback, callback.get());
      if (command.m_Return.Value == CL_SUCCESS) {
        callback.release();
      }
    } else {
      command.m_Return.Value =
          realFunction(event, command_exec_callback_type, pfn_notify, user_data);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    return command.m_Return.Value;
  });
}

} // namespace

void RefuseForStream(const std::string& command,
                     const std::string& reason,
                     const char* withoutStream) {
  if (RecordingEnabled()) {
    throw std::runtime_error(reason + " The recording stops here, before " + command + ".");
  }
  WarnOnce((reason + " No stream is recorded, so " + command + " " + withoutStream + ".").c_str());
}

void* GetCustomRecorderWrapper(const char* name) {
  struct WrapperEntry {
    const char* Name;
    void* Wrapper;
  };
  static const WrapperEntry entries[] = {
      {"clSetKernelArg", CheckedWrapper<decltype(&::clSetKernelArg)>(&Wrapper_clSetKernelArg)},
      {"clEnqueueMapBuffer",
       CheckedWrapper<decltype(&::clEnqueueMapBuffer)>(&Wrapper_clEnqueueMapBuffer)},
      {"clEnqueueWriteImage",
       CheckedWrapper<decltype(&::clEnqueueWriteImage)>(&Wrapper_clEnqueueWriteImage)},
      {"clEnqueueMapImage",
       CheckedWrapper<decltype(&::clEnqueueMapImage)>(&Wrapper_clEnqueueMapImage)},
      {"clEnqueueUnmapMemObject",
       CheckedWrapper<decltype(&::clEnqueueUnmapMemObject)>(&Wrapper_clEnqueueUnmapMemObject)},
      {"clSVMAlloc", CheckedWrapper<decltype(&::clSVMAlloc)>(&Wrapper_clSVMAlloc)},
      {"clSVMFree", CheckedWrapper<decltype(&::clSVMFree)>(&Wrapper_clSVMFree)},
      {"clEnqueueSVMFree",
       CheckedWrapper<decltype(&::clEnqueueSVMFree)>(&Wrapper_clEnqueueSVMFree)},
      {"clEnqueueSVMMemcpy",
       CheckedWrapper<decltype(&::clEnqueueSVMMemcpy)>(&Wrapper_clEnqueueSVMMemcpy)},
      {"clEnqueueSVMMap", CheckedWrapper<decltype(&::clEnqueueSVMMap)>(&Wrapper_clEnqueueSVMMap)},
      {"clCreateBuffer", CheckedWrapper<decltype(&::clCreateBuffer)>(&Wrapper_clCreateBuffer)},
      {"clCreateBufferWithProperties", CheckedWrapper<decltype(&::clCreateBufferWithProperties)>(
                                           &Wrapper_clCreateBufferWithProperties)},
      {"clCreateBufferWithPropertiesINTEL",
       CheckedWrapper<decltype(&::clCreateBufferWithPropertiesINTEL)>(
           &Wrapper_clCreateBufferWithPropertiesINTEL)},
      {"clEnqueueSVMUnmap",
       CheckedWrapper<decltype(&::clEnqueueSVMUnmap)>(&Wrapper_clEnqueueSVMUnmap)},
      {"clDeviceMemAllocINTEL",
       CheckedWrapper<decltype(&::clDeviceMemAllocINTEL)>(&Wrapper_clDeviceMemAllocINTEL)},
      {"clHostMemAllocINTEL",
       CheckedWrapper<decltype(&::clHostMemAllocINTEL)>(&Wrapper_clHostMemAllocINTEL)},
      {"clSharedMemAllocINTEL",
       CheckedWrapper<decltype(&::clSharedMemAllocINTEL)>(&Wrapper_clSharedMemAllocINTEL)},
      {"clMemFreeINTEL", CheckedWrapper<decltype(&::clMemFreeINTEL)>(&Wrapper_clMemFreeINTEL)},
      {"clMemBlockingFreeINTEL",
       CheckedWrapper<decltype(&::clMemBlockingFreeINTEL)>(&Wrapper_clMemBlockingFreeINTEL)},
      {"clEnqueueMemcpyINTEL",
       CheckedWrapper<decltype(&::clEnqueueMemcpyINTEL)>(&Wrapper_clEnqueueMemcpyINTEL)},
      {"clSetEventCallback",
       CheckedWrapper<decltype(&::clSetEventCallback)>(&Wrapper_clSetEventCallback)},
      {"clGetExtensionFunctionAddress", CheckedWrapper<decltype(&::clGetExtensionFunctionAddress)>(
                                            &Wrapper_clGetExtensionFunctionAddress)},
      {"clGetExtensionFunctionAddressForPlatform",
       CheckedWrapper<decltype(&::clGetExtensionFunctionAddressForPlatform)>(
           &Wrapper_clGetExtensionFunctionAddressForPlatform)},
  };
  for (const WrapperEntry& entry : entries) {
    if (std::strcmp(name, entry.Name) == 0) {
      return entry.Wrapper;
    }
  }
  return nullptr;
}

} // namespace gits::opencl
