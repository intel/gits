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
// A stream holds a marker for a call of either of the two: they are not enabled for capture.
//
// clEnqueueWriteImage: the memory the command reads takes as many bytes as the region of the
// image says, whose pixels have the size the driver reports for the image.
//
// clEnqueueMapBuffer, clEnqueueMapImage and clEnqueueUnmapMemObject: what the application
// writes to a mapped region reaches the driver through no command. The unmap of a region
// mapped for writing holds the region as the application left it, which the player copies to
// the region it mapped before it unmaps it; a region mapped for reading only is not written
// back.

#include "recorderWrappers.h"

#include "captureManager.h"
#include "clDispatchAuto.h"
#include "clTypes.h"
#include "commandsAuto.h"
#include "driverRouting.h"
#include "handleArgumentUpdaters.h"
#include "imageQuery.h"
#include "kernelArgKindService.h"
#include "log.h"
#include "unsupportedCommand.h"

#include <windows.h>

#include <cstring>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_set>
#include <utility>
#include <vector>

namespace gits::opencl {

namespace {

// Logs `message` followed by `name`, once per distinct text.
void WarnOnce(const char* message, const char* name = "") {
  static std::mutex warningMutex;
  static std::unordered_set<std::string> alreadyWarned;
  std::string text = std::string(message) + name;
  const std::lock_guard lock(warningMutex);
  if (alreadyWarned.insert(text).second) {
    LOG_WARNING << text;
  }
}

// The wrapper of the intercepted command `name`, which the recorder has.
void* GetRecorderWrapper(const char* name) {
  void* wrapper = FindRecorderWrapper(name);
  if (wrapper == nullptr) {
    FatalWrapperError("recorder wrapper lookup", name);
  }
  return wrapper;
}

// The platforms of the real OpenCL library.
std::vector<cl_platform_id> GetRealPlatforms() {
  const auto getPlatformIDs = g_DispatchTable.clGetPlatformIDs.load(std::memory_order_acquire);
  cl_uint count = 0;
  if (getPlatformIDs(0, nullptr, &count) != CL_SUCCESS || count == 0) {
    return {};
  }
  std::vector<cl_platform_id> platforms(count);
  if (getPlatformIDs(count, platforms.data(), &count) != CL_SUCCESS) {
    return {};
  }
  platforms.resize(count);
  return platforms;
}

// Asks every platform of the real library for its function `name` and binds each one
// returned to the driver of its platform. Returns the number of functions bound.
size_t BindFunctionOfEveryPlatform(const CommandBinding& binding, const char* name) {
  const auto getFunctionForPlatform =
      g_DispatchTable.clGetExtensionFunctionAddressForPlatform.load(std::memory_order_acquire);
  size_t bound = 0;
  for (const cl_platform_id platform : GetRealPlatforms()) {
    void* function = getFunctionForPlatform(platform, name);
    if (function != nullptr) {
      binding.BindDriverFunction(GetDriverId(platform), function);
      ++bound;
    }
  }
  return bound;
}

// The pointer to hand the application for the function `name`, which the real library
// returned as the valid `realFunction` when asked for `platform`, or for no platform in
// particular if `platform` is null.
void* FunctionForApplication(const char* name, void* realFunction, cl_platform_id platform) {
  const CommandBinding* binding = FindCommandBinding(name);
  if (binding == nullptr) {
    // Asked for no platform in particular, the real library chose the driver whose
    // function this is; the application gets that same function.
    WarnOnce("The OpenCL library provides a function that GITS has no wrapper for. It is "
             "passed to the application unmodified, and GITS will not observe calls to "
             "it: ",
             name);
    return realFunction;
  }

  if (!binding->IsRoutedByDriver()) {
    if (!binding->BindLibraryFunction(realFunction)) {
      WarnOnce("The OpenCL library returned a function other than the one already in use, "
               "for a command that takes no object to tell the two apart by. It is "
               "reported to the application as unavailable: ",
               name);
      return nullptr;
    }
    return GetRecorderWrapper(name);
  }

  if (platform != nullptr) {
    binding->BindDriverFunction(GetDriverId(platform), realFunction);
    return GetRecorderWrapper(name);
  }

  // Without a platform there is no telling which driver `realFunction` belongs to, and
  // the wrapper has to reach the function of whichever driver owns the objects it is
  // called with. Ask every platform for its own function instead.
  if (BindFunctionOfEveryPlatform(*binding, name) == 0) {
    WarnOnce("The OpenCL library returned a function when asked for no platform in "
             "particular, but no platform returns it when asked directly, so the driver "
             "it belongs to is unknown. It is reported to the application as unavailable: ",
             name);
    return nullptr;
  }
  return GetRecorderWrapper(name);
}

// The body of the wrappers of `command`, one of the two commands that return extension
// functions. `getRealFunction` asks the real library for the function `name`, for
// `platform` or for no platform in particular if `platform` is null.
template <typename GetRealFunction>
void* LookUpExtensionFunction(const char* command,
                              const char* name,
                              cl_platform_id platform,
                              GetRealFunction getRealFunction) {
  LogCommandName(command);
  const uint64_t key = RecordingEnabled() ? CaptureManager::Get().CreateCommandKey() : 0;
  void* realFunction = getRealFunction();
  // If the real library does not have this function, report that faithfully.
  void* function = nullptr;
  if (realFunction != nullptr && name != nullptr) {
    function = FunctionForApplication(name, realFunction, platform);
  }
  if (RecordingEnabled()) {
    ReportUnsupportedCommand(command, key);
  }
  return function;
}

void* CL_API_CALL Wrapper_clGetExtensionFunctionAddress(const char* func_name) noexcept {
  static constexpr char command[] = "clGetExtensionFunctionAddress";
  return CallOrDie(command, [&] {
    return LookUpExtensionFunction(command, func_name, nullptr, [&] {
      return g_DispatchTable.clGetExtensionFunctionAddress.load(std::memory_order_acquire)(
          func_name);
    });
  });
}

void* CL_API_CALL Wrapper_clGetExtensionFunctionAddressForPlatform(cl_platform_id platform,
                                                                   const char* func_name) noexcept {
  static constexpr char command[] = "clGetExtensionFunctionAddressForPlatform";
  return CallOrDie(command, [&] {
    return LookUpExtensionFunction(command, func_name, platform, [&] {
      return g_DispatchTable.clGetExtensionFunctionAddressForPlatform.load(
          std::memory_order_acquire)(platform, func_name);
    });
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
  return CallOrDie("clSetKernelArg", [&] {
    LogCommandName("clSetKernelArg");
    const auto realFunction = g_DispatchTable.clSetKernelArg.load(std::memory_order_acquire);
    if (!RecordingEnabled()) {
      return realFunction(kernel, arg_index, arg_size, arg_value);
    }
    CaptureManager& manager = CaptureManager::Get();
    const uint64_t key = manager.CreateCommandKey();
    clSetKernelArgCommand command(GetCurrentThreadId(), kernel, arg_index, arg_size, arg_value);
    command.m_Key = key;
    UpdateHandle(manager, command.m_kernel);
    const KernelArgKind kind = GetKernelArgKind(command.m_kernel, arg_index, command.m_arg_value);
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
// the map returned. A driver may map several regions of an object at one address; the unmap
// of that address unmaps the most recent of them.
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
  return CallOrDie("clEnqueueMapBuffer", [&] {
    LogCommandName("clEnqueueMapBuffer");
    const auto realFunction = g_DispatchTable.clEnqueueMapBuffer.load(std::memory_order_acquire);
    if (!RecordingEnabled()) {
      return realFunction(command_queue, buffer, blocking_map, map_flags, offset, size,
                          num_events_in_wait_list, event_wait_list, event, errcode_ret);
    }
    CaptureManager& manager = CaptureManager::Get();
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
    if (mapped != nullptr) {
      command.m_event.Capture(event, 1);
      UpdateOutputHandle(manager, command.m_event);
      GetMappedRegions().Mapped(buffer, mapped, size, map_flags);
    } else {
      command.m_event.Capture(event, 0);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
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
  return CallOrDie("clEnqueueWriteImage", [&] {
    LogCommandName("clEnqueueWriteImage");
    const auto realFunction = g_DispatchTable.clEnqueueWriteImage.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(command_queue, image, blocking_write, origin, region, input_row_pitch,
                          input_slice_pitch, ptr, num_events_in_wait_list, event_wait_list, event);
    }
    CaptureManager& manager = CaptureManager::Get();
    const uint64_t key = manager.CreateCommandKey();
    clEnqueueWriteImageCommand command(GetCurrentThreadId(), command_queue, image, blocking_write,
                                       origin, region, input_row_pitch, input_slice_pitch, ptr,
                                       num_events_in_wait_list, event_wait_list);
    command.m_Key = key;
    if (ptr != nullptr) {
      const size_t bytes = ImageRegionBytes(image, region, input_row_pitch, input_slice_pitch);
      command.m_ptr.Capture(static_cast<const uint8_t*>(ptr), bytes);
    }
    UpdateHandle(manager, command.m_command_queue);
    UpdateHandle(manager, command.m_image);
    UpdateHandle(manager, command.m_event_wait_list);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    command.m_Return.Value =
        realFunction(command_queue, image, blocking_write, origin, region, input_row_pitch,
                     input_slice_pitch, ptr, num_events_in_wait_list, event_wait_list, event);
    if (command.m_Return.Value == CL_SUCCESS) {
      command.m_event.Capture(event, 1);
      UpdateOutputHandle(manager, command.m_event);
    } else {
      command.m_event.Capture(event, 0);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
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
  return CallOrDie("clEnqueueMapImage", [&] {
    LogCommandName("clEnqueueMapImage");
    const auto realFunction = g_DispatchTable.clEnqueueMapImage.load(std::memory_order_acquire);
    if (!CaptureActive()) {
      return realFunction(command_queue, image, blocking_map, map_flags, origin, region,
                          image_row_pitch, image_slice_pitch, num_events_in_wait_list,
                          event_wait_list, event, errcode_ret);
    }
    CaptureManager& manager = CaptureManager::Get();
    const uint64_t key = manager.CreateCommandKey();
    clEnqueueMapImageCommand command(GetCurrentThreadId(), command_queue, image, blocking_map,
                                     map_flags, origin, region, num_events_in_wait_list,
                                     event_wait_list);
    command.m_Key = key;
    UpdateHandle(manager, command.m_command_queue);
    UpdateHandle(manager, command.m_image);
    UpdateHandle(manager, command.m_event_wait_list);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    void* mapped = realFunction(command_queue, image, blocking_map, map_flags, origin, region,
                                image_row_pitch, image_slice_pitch, num_events_in_wait_list,
                                event_wait_list, event, errcode_ret);
    command.m_Return.Value = reinterpret_cast<uintptr_t>(mapped);
    command.m_errcode_ret.Capture(errcode_ret, 1);
    if (mapped != nullptr) {
      command.m_image_row_pitch.Capture(image_row_pitch, 1);
      command.m_image_slice_pitch.Capture(image_slice_pitch, 1);
      command.m_event.Capture(event, 1);
      UpdateOutputHandle(manager, command.m_event);
      // The pitches the driver returned are those of the mapped memory. The driver need not
      // write the slice pitch for an image that has no slices.
      const size_t rowPitch = image_row_pitch != nullptr ? *image_row_pitch : 0;
      const size_t slicePitch = image_slice_pitch != nullptr ? *image_slice_pitch : 0;
      const size_t bytes = ImageRegionBytes(image, region, rowPitch, slicePitch);
      GetMappedRegions().Mapped(image, mapped, bytes, map_flags);
    } else {
      command.m_image_row_pitch.Capture(image_row_pitch, 0);
      command.m_image_slice_pitch.Capture(image_slice_pitch, 0);
      command.m_event.Capture(event, 0);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    return mapped;
  });
}

// The region is read before the driver is called: once the unmap is enqueued, the driver may
// take the region back at any time.
cl_int CL_API_CALL Wrapper_clEnqueueUnmapMemObject(cl_command_queue command_queue,
                                                   cl_mem memobj,
                                                   void* mapped_ptr,
                                                   cl_uint num_events_in_wait_list,
                                                   const cl_event* event_wait_list,
                                                   cl_event* event) noexcept {
  return CallOrDie("clEnqueueUnmapMemObject", [&] {
    LogCommandName("clEnqueueUnmapMemObject");
    const auto realFunction =
        g_DispatchTable.clEnqueueUnmapMemObject.load(std::memory_order_acquire);
    if (!RecordingEnabled()) {
      return realFunction(command_queue, memobj, mapped_ptr, num_events_in_wait_list,
                          event_wait_list, event);
    }
    CaptureManager& manager = CaptureManager::Get();
    const uint64_t key = manager.CreateCommandKey();
    clEnqueueUnmapMemObjectCommand command(GetCurrentThreadId(), command_queue, memobj, mapped_ptr,
                                           num_events_in_wait_list, event_wait_list);
    command.m_Key = key;
    UpdateHandle(manager, command.m_command_queue);
    UpdateHandle(manager, command.m_memobj);
    UpdateHandle(manager, command.m_event_wait_list);
    auto& regions = GetMappedRegions();
    const std::optional<MappedRegions::Region> region = regions.Find(memobj, mapped_ptr);
    if (region && region->Written) {
      const auto* bytes = static_cast<const uint8_t*>(mapped_ptr);
      command.m_mapped_ptr.HasData = true;
      command.m_mapped_ptr.Data.assign(bytes, bytes + region->Size);
    }
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }
    command.m_Return.Value = realFunction(command_queue, memobj, mapped_ptr,
                                          num_events_in_wait_list, event_wait_list, event);
    if (command.m_Return.Value == CL_SUCCESS) {
      command.m_event.Capture(event, 1);
      UpdateOutputHandle(manager, command.m_event);
      regions.Unmapped(memobj, mapped_ptr);
    } else {
      command.m_event.Capture(event, 0);
    }
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
    return command.m_Return.Value;
  });
}

} // namespace

void* GetCustomRecorderWrapper(const char* name) {
  if (std::strcmp(name, "clSetKernelArg") == 0) {
    return CheckedWrapper<decltype(&::clSetKernelArg)>(&Wrapper_clSetKernelArg);
  }
  if (std::strcmp(name, "clEnqueueMapBuffer") == 0) {
    return CheckedWrapper<decltype(&::clEnqueueMapBuffer)>(&Wrapper_clEnqueueMapBuffer);
  }
  if (std::strcmp(name, "clEnqueueWriteImage") == 0) {
    return CheckedWrapper<decltype(&::clEnqueueWriteImage)>(&Wrapper_clEnqueueWriteImage);
  }
  if (std::strcmp(name, "clEnqueueMapImage") == 0) {
    return CheckedWrapper<decltype(&::clEnqueueMapImage)>(&Wrapper_clEnqueueMapImage);
  }
  if (std::strcmp(name, "clEnqueueUnmapMemObject") == 0) {
    return CheckedWrapper<decltype(&::clEnqueueUnmapMemObject)>(&Wrapper_clEnqueueUnmapMemObject);
  }
  if (std::strcmp(name, "clGetExtensionFunctionAddress") == 0) {
    return CheckedWrapper<decltype(&::clGetExtensionFunctionAddress)>(
        &Wrapper_clGetExtensionFunctionAddress);
  }
  if (std::strcmp(name, "clGetExtensionFunctionAddressForPlatform") == 0) {
    return CheckedWrapper<decltype(&::clGetExtensionFunctionAddressForPlatform)>(
        &Wrapper_clGetExtensionFunctionAddressForPlatform);
  }
  return nullptr;
}

} // namespace gits::opencl
