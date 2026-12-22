// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "hostPtrMemoryCapture.h"

#include "captureManager.h"
#include "clDispatchAuto.h"
#include "commandsAuto.h"
#include "commandsCustom.h"
#include "handleArgumentUpdaters.h"
#include "handleMapService.h"
#include "hostPtrObjectService.h"
#include "imageQuery.h"
#include "log.h"
#include "memProperties.h"
#include "recorderWrappers.h"
#include "usmMemoryCapture.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <optional>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

namespace gits::opencl {

namespace {

thread_local bool t_RecordsUpdate = false;

// Marks the commands the calling thread gives the layers while it lives as those of an update
// (see RecordsMemObjectUpdate); not the calls to the driver in between, during which a callback
// of the application may call OpenCL on the thread.
class UpdateDelivery {
public:
  UpdateDelivery() : m_Previous(std::exchange(t_RecordsUpdate, true)) {}
  ~UpdateDelivery() {
    t_RecordsUpdate = m_Previous;
  }
  UpdateDelivery(const UpdateDelivery&) = delete;
  UpdateDelivery& operator=(const UpdateDelivery&) = delete;

private:
  bool m_Previous{};
};

// The user events the application created and did not set yet (see UpdateBlocks).
std::atomic<int64_t> g_UnsetUserEvents{0};

// How many devices of a context share memory with the host (CL_DEVICE_HOST_UNIFIED_MEMORY).
enum class Sharing {
  None,
  Some,
  All,
};

Sharing SharingOf(cl_context context) {
  const auto getContextInfo = g_DispatchTable.clGetContextInfo.load(std::memory_order_acquire);
  size_t size = 0;
  if (getContextInfo(context, CL_CONTEXT_DEVICES, 0, nullptr, &size) != CL_SUCCESS) {
    return Sharing::None;
  }
  std::vector<cl_device_id> devices(size / sizeof(cl_device_id));
  if (devices.empty() ||
      getContextInfo(context, CL_CONTEXT_DEVICES, size, devices.data(), nullptr) != CL_SUCCESS) {
    return Sharing::None;
  }
  const auto getDeviceInfo = g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire);
  size_t sharing = 0;
  for (const cl_device_id device : devices) {
    cl_bool unified = CL_FALSE;
    if (getDeviceInfo(device, CL_DEVICE_HOST_UNIFIED_MEMORY, sizeof(unified), &unified, nullptr) ==
            CL_SUCCESS &&
        unified != CL_FALSE) {
      ++sharing;
    }
  }
  if (sharing == 0) {
    return Sharing::None;
  }
  return sharing == devices.size() ? Sharing::All : Sharing::Some;
}

// The layout of `image` in the memory of the host, with the pitches the application gave, 0 for
// those the driver computes. Nothing for a buffer.
std::optional<HostImageLayout> LayoutOf(cl_mem image, size_t rowPitch, size_t slicePitch) {
  ImageProperties properties;
  if (!QueryImageProperties(image, properties) || properties.Type == CL_MEM_OBJECT_BUFFER) {
    return std::nullopt;
  }
  HostImageLayout layout;
  layout.Type = properties.Type;
  layout.ElementSize = properties.ElementSize;
  const auto getImageInfo = g_DispatchTable.clGetImageInfo.load(std::memory_order_acquire);
  for (const auto& [name, value] :
       {std::pair{CL_IMAGE_WIDTH, &layout.Width}, std::pair{CL_IMAGE_HEIGHT, &layout.Height},
        std::pair{CL_IMAGE_DEPTH, &layout.Depth},
        std::pair{CL_IMAGE_ARRAY_SIZE, &layout.ArraySize}}) {
    if (getImageInfo(image, name, sizeof(size_t), value, nullptr) != CL_SUCCESS) {
      *value = 0;
    }
  }
  layout.RowPitch = rowPitch != 0 ? rowPitch : layout.Width * layout.ElementSize;
  if (slicePitch != 0) {
    layout.SlicePitch = slicePitch;
  } else if (layout.Type == CL_MEM_OBJECT_IMAGE1D_ARRAY) {
    layout.SlicePitch = layout.RowPitch;
  } else {
    layout.SlicePitch = layout.RowPitch * layout.Height;
  }
  return layout;
}

// Keeps the object `created` returns if `command` created it with CL_MEM_USE_HOST_PTR (`flags`)
// over memory of the host, `hostPtr`, in `context`; an image with the pitches the application
// gave.
void KeepCreated(const char* command,
                 cl_context context,
                 cl_mem_flags flags,
                 const SvmOrHostPointerArgument& hostPtr,
                 const HandleArgument<cl_mem>& created,
                 size_t rowPitch = 0,
                 size_t slicePitch = 0) {
  if (created.Value == nullptr || created.Key == 0 || (flags & CL_MEM_USE_HOST_PTR) == 0 ||
      !hostPtr.InHostMemory || hostPtr.Size() == 0) {
    return;
  }
  const Sharing sharing = SharingOf(context);
  if (sharing == Sharing::None) {
    return;
  }
  auto& objects = HostPtrObjectService::Get();
  if (sharing == Sharing::Some) {
    objects.Created(created.Key, hostPtr.Value, hostPtr.Size(),
                    HostPtrObjectService::Hash(hostPtr.Bytes(), hostPtr.Size()));
    return;
  }
  const uint64_t allocation =
      UsmMemoryService::Get().AllocatedForMemObject(hostPtr.Value, hostPtr.Size(), created.Key);
  if (allocation == 0) {
    RefuseForStream(command,
                    std::string(command) +
                        " creates a memory object with CL_MEM_USE_HOST_PTR over memory of the "
                        "host that another such object, which still exists, uses as well. The "
                        "OpenCL recorder cannot tell which object the host wrote through, so it "
                        "does not support memory objects whose memory overlaps.",
                    GIVEN_TO_LAYERS_AS_USUAL);
    return;
  }
  objects.Created(created.Key, {created.Value, hostPtr.Value, hostPtr.Size(), allocation,
                                LayoutOf(created.Value, rowPitch, slicePitch)});
}

// An image created from the buffer of `desc`, if any, uses the memory of the buffer.
void KeepImageOfBuffer(const ImageDescArgument& desc, const HandleArgument<cl_mem>& created) {
  if (created.Value != nullptr && created.Key != 0 && desc.MemObjectKey != 0) {
    HostPtrObjectService::Get().Derived(created.Key, desc.MemObjectKey, 0);
  }
}

template <typename CommandT>
cl_mem_flags IntelFlagsOf(const CommandT& command) {
  const auto& properties = command.m_properties.Value;
  return IntelMemFlags(command.m_flags.Value, properties.data(), properties.size());
}

const void* PointerTo(uint64_t address) {
  return reinterpret_cast<const void*>(static_cast<uintptr_t>(address));
}

// Stops the recording at `command` if the host changed the memory `object` uses since the object
// was created, and this is the first command that uses it.
void Check(const char* command, GITSKey object) {
  const auto unchecked = HostPtrObjectService::Get().TakeUnchecked(object);
  if (!unchecked || HostPtrObjectService::Hash(PointerTo(unchecked->Address), unchecked->Size) ==
                        unchecked->Hash) {
    return;
  }
  RefuseForStream(command,
                  std::string(command) +
                      " uses a memory object created with CL_MEM_USE_HOST_PTR whose memory the "
                      "host wrote after the object was created, without a command such as a "
                      "write or a map. Only some devices of its context share memory with the "
                      "host and see what the host wrote, so the stream cannot replay it for all "
                      "of them alike. The OpenCL recorder does not support such writes.",
                  GIVEN_TO_LAYERS_AS_USUAL);
}

GITSKey KeyOf(cl_mem memObject) {
  return memObject != nullptr ? HandleMapService::Get().TryGetKey(memObject) : 0;
}

template <typename CommandT>
cl_event EventOf(const CommandT& command) {
  return command.m_event.HasValue && !command.m_event.Value.empty() ? command.m_event.Value[0]
                                                                    : nullptr;
}

template <typename CommandT>
void GiveToLayers(CaptureManager& manager, CommandT& command) {
  for (Layer* layer : manager.GetPreLayers()) {
    layer->Pre(command);
  }
  for (Layer* layer : manager.GetPostLayers()) {
    layer->Post(command);
  }
}

// Whether the writes of an update of `queue` block, so that the commands of other queues that
// come after them in the stream do not run before them. On an in-order queue a blocking write
// would wait for the commands enqueued before it, also for one that waits for a user event the
// application sets only after the command of the update, so the writes do not block while a
// user event is not set; the commands of the queue run after them anyway. On an out-of-order
// queue nothing else orders them before the command.
cl_bool UpdateBlocks(cl_command_queue queue) {
  cl_command_queue_properties properties = 0;
  g_DispatchTable.clGetCommandQueueInfo.load(std::memory_order_acquire)(
      queue, CL_QUEUE_PROPERTIES, sizeof(properties), &properties, nullptr);
  return (properties & CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE) != 0 ||
                 g_UnsetUserEvents.load(std::memory_order_relaxed) == 0
             ? CL_TRUE
             : CL_FALSE;
}

// Follows the objects created with CL_MEM_USE_HOST_PTR, those that use their memory, the kernel
// arguments set to them and the commands that may write them.
class HostPtrMemoryLayer : public Layer {
public:
  HostPtrMemoryLayer() : Layer("HostPtrMemoryLayer") {}

  void Post(clCreateBufferCommand& command) override {
    KeepCreated("clCreateBuffer", command.m_context.Value, command.m_flags.Value,
                command.m_host_ptr, command.m_Return);
  }
  void Post(clCreateBufferWithPropertiesCommand& command) override {
    KeepCreated("clCreateBufferWithProperties", command.m_context.Value, command.m_flags.Value,
                command.m_host_ptr, command.m_Return);
  }
  void Post(clCreateBufferWithPropertiesINTELCommand& command) override {
    KeepCreated("clCreateBufferWithPropertiesINTEL", command.m_context.Value, IntelFlagsOf(command),
                command.m_host_ptr, command.m_Return);
  }
  void Post(clCreateImageCommand& command) override {
    const cl_image_desc& desc = command.m_image_desc.Value;
    KeepCreated("clCreateImage", command.m_context.Value, command.m_flags.Value, command.m_host_ptr,
                command.m_Return, desc.image_row_pitch, desc.image_slice_pitch);
    KeepImageOfBuffer(command.m_image_desc, command.m_Return);
  }
  void Post(clCreateImageWithPropertiesCommand& command) override {
    const cl_image_desc& desc = command.m_image_desc.Value;
    KeepCreated("clCreateImageWithProperties", command.m_context.Value, command.m_flags.Value,
                command.m_host_ptr, command.m_Return, desc.image_row_pitch, desc.image_slice_pitch);
    KeepImageOfBuffer(command.m_image_desc, command.m_Return);
  }
  void Post(clCreateImageWithPropertiesINTELCommand& command) override {
    const cl_image_desc& desc = command.m_imageDesc.Value;
    KeepCreated("clCreateImageWithPropertiesINTEL", command.m_context.Value, IntelFlagsOf(command),
                command.m_hostPtr, command.m_Return, desc.image_row_pitch, desc.image_slice_pitch);
    KeepImageOfBuffer(command.m_imageDesc, command.m_Return);
  }
  void Post(clCreateImage2DCommand& command) override {
    KeepCreated("clCreateImage2D", command.m_context.Value, command.m_flags.Value,
                command.m_host_ptr, command.m_Return, command.m_image_row_pitch.Value);
  }
  void Post(clCreateImage3DCommand& command) override {
    KeepCreated("clCreateImage3D", command.m_context.Value, command.m_flags.Value,
                command.m_host_ptr, command.m_Return, command.m_image_row_pitch.Value,
                command.m_image_slice_pitch.Value);
  }
  void Post(clCreateSubBufferCommand& command) override {
    if (command.m_Return.Value != nullptr && command.m_Return.Key != 0 &&
        command.m_buffer_create_info.HasValue) {
      m_Objects.Derived(command.m_Return.Key, command.m_buffer.Key,
                        command.m_buffer_create_info.Value.origin);
    }
  }
  void Post(clSetKernelArgCommand& command) override {
    if (command.m_Return.Value != CL_SUCCESS || !m_Objects.HasObjects()) {
      return;
    }
    const auto& value = command.m_arg_value;
    const GITSKey object =
        value.ContentType == KernelArgValueArgument::Content::MemObject ? value.Key : 0;
    const auto memory = object != 0 ? m_Objects.Find(object) : std::nullopt;
    if (memory && memory->Followed) {
      UsmMemoryService::Get().SetKernelArg(command.m_kernel.Key, command.m_arg_index.Value,
                                           memory->Address + memory->Offset);
      m_Objects.ClearKernelArg(command.m_kernel.Key, command.m_arg_index.Value);
      return;
    }
    m_Objects.SetKernelArg(command.m_kernel.Key, command.m_arg_index.Value, object);
  }
  void Post(clCloneKernelCommand& command) override {
    if (command.m_Return.Key != 0) {
      m_Objects.CloneKernel(command.m_source_kernel.Key, command.m_Return.Key);
    }
  }

  void Post(clEnqueueWriteBufferCommand& command) override {
    Written("clEnqueueWriteBuffer", command, command.m_buffer, command.m_blocking_write.Value);
  }
  void Post(clEnqueueWriteBufferRectCommand& command) override {
    Written("clEnqueueWriteBufferRect", command, command.m_buffer, command.m_blocking_write.Value);
  }
  void Post(clEnqueueWriteImageCommand& command) override {
    Written("clEnqueueWriteImage", command, command.m_image, command.m_blocking_write.Value);
  }
  void Post(clEnqueueFillBufferCommand& command) override {
    Written("clEnqueueFillBuffer", command, command.m_buffer, CL_FALSE);
  }
  void Post(clEnqueueFillImageCommand& command) override {
    Written("clEnqueueFillImage", command, command.m_image, CL_FALSE);
  }
  void Post(clEnqueueCopyBufferCommand& command) override {
    Read("clEnqueueCopyBuffer", command, command.m_src_buffer, CL_FALSE);
    Written("clEnqueueCopyBuffer", command, command.m_dst_buffer, CL_FALSE);
  }
  void Post(clEnqueueCopyBufferRectCommand& command) override {
    Read("clEnqueueCopyBufferRect", command, command.m_src_buffer, CL_FALSE);
    Written("clEnqueueCopyBufferRect", command, command.m_dst_buffer, CL_FALSE);
  }
  void Post(clEnqueueCopyImageCommand& command) override {
    Read("clEnqueueCopyImage", command, command.m_src_image, CL_FALSE);
    Written("clEnqueueCopyImage", command, command.m_dst_image, CL_FALSE);
  }
  void Post(clEnqueueCopyImageToBufferCommand& command) override {
    Read("clEnqueueCopyImageToBuffer", command, command.m_src_image, CL_FALSE);
    Written("clEnqueueCopyImageToBuffer", command, command.m_dst_buffer, CL_FALSE);
  }
  void Post(clEnqueueCopyBufferToImageCommand& command) override {
    Read("clEnqueueCopyBufferToImage", command, command.m_src_buffer, CL_FALSE);
    Written("clEnqueueCopyBufferToImage", command, command.m_dst_image, CL_FALSE);
  }
  void Post(clEnqueueReadBufferCommand& command) override {
    Read("clEnqueueReadBuffer", command, command.m_buffer, command.m_blocking_read.Value);
  }
  void Post(clEnqueueReadBufferRectCommand& command) override {
    Read("clEnqueueReadBufferRect", command, command.m_buffer, command.m_blocking_read.Value);
  }
  void Post(clEnqueueReadImageCommand& command) override {
    Read("clEnqueueReadImage", command, command.m_image, command.m_blocking_read.Value);
  }

  void Post(clCreateUserEventCommand& command) override {
    if (command.m_Return.Value != nullptr) {
      g_UnsetUserEvents.fetch_add(1, std::memory_order_relaxed);
    }
  }
  void Post(clSetUserEventStatusCommand& command) override {
    if (command.m_Return.Value == CL_SUCCESS) {
      g_UnsetUserEvents.fetch_sub(1, std::memory_order_relaxed);
    }
  }

private:
  // `command`, of `name`, reads the memory of `object`, after the call returned unless
  // `blocking`, which the next update of the memory does not overwrite before it (see
  // UsmMemoryService::ReadByCommandAt).
  template <typename CommandT>
  void Read(const char* name,
            const CommandT& command,
            const HandleArgument<cl_mem>& object,
            cl_bool blocking) {
    if (blocking != CL_FALSE || command.m_Return.Value != CL_SUCCESS || !m_Objects.HasObjects()) {
      return;
    }
    const auto memory = m_Objects.Find(object.Key);
    if (memory && memory->Followed) {
      UsmReadByCommandAt(name, memory->Address + memory->Offset, command.m_command_queue.Value,
                         command.m_command_queue.Key, EventOf(command));
    }
  }

  // `command`, of `name`, may write the memory of `object`, and returned once it ended if
  // `blocking`.
  template <typename CommandT>
  void Written(const char* name,
               const CommandT& command,
               const HandleArgument<cl_mem>& object,
               cl_bool blocking) {
    if (t_RecordsUpdate || command.m_Return.Value != CL_SUCCESS || !m_Objects.HasObjects()) {
      return;
    }
    const auto memory = m_Objects.Find(object.Key);
    if (memory && memory->Followed) {
      UsmWrittenAt(name, memory->Address + memory->Offset, command.m_command_queue.Value,
                   command.m_command_queue.Key, EventOf(command), blocking != CL_FALSE);
    }
  }

  HostPtrObjectService& m_Objects = HostPtrObjectService::Get();
};

// The writes of the update of a memory object, at the keys the update took.
class UpdateWriter {
public:
  UpdateWriter(UsmMemoryService::Update& update, cl_command_queue queue)
      : m_Manager(CaptureManager::Get()), m_Queue(queue), m_Blocking(UpdateBlocks(queue)) {
    if (update.Key != 0) {
      m_Keys.push_back(update.Key);
    }
    m_Keys.insert(m_Keys.end(), update.MoreKeys.begin(), update.MoreKeys.end());
  }

  uint64_t NextKey() {
    return m_Next < m_Keys.size() ? m_Keys[m_Next++] : m_Manager.CreateCommandKey();
  }

  void WaitFor(uint64_t address, std::vector<uint64_t> events) {
    UsmMemoryUpdateCommand command(GetCurrentThreadId());
    command.m_Key = NextKey();
    command.m_Address = address;
    command.m_WriterEvents = std::move(events);
    const UpdateDelivery delivery;
    GiveToLayers(m_Manager, command);
  }

  void WriteBuffer(cl_mem buffer, uint64_t offset, std::vector<uint8_t> data) {
    clEnqueueWriteBufferCommand command(GetCurrentThreadId(), m_Queue, buffer, m_Blocking, offset,
                                        data.size(), data.data(), 0, nullptr);
    command.m_Key = NextKey();
    UpdateHandle(m_Manager, command.m_buffer);
    Give(command, std::move(data));
  }

  void WriteImage(cl_mem image, uint64_t address, const HostImageWrite& write) {
    const auto* bytes = static_cast<const uint8_t*>(PointerTo(address + write.Offset));
    clEnqueueWriteImageCommand command(GetCurrentThreadId(), m_Queue, image, m_Blocking,
                                       write.Origin.data(), write.Region.data(), write.RowPitch,
                                       write.SlicePitch, bytes, 0, nullptr);
    command.m_Key = NextKey();
    UpdateHandle(m_Manager, command.m_image);
    command.m_origin.Capture(write.Origin.data(), ImageOriginCount(image));
    Give(command, std::vector<uint8_t>(bytes, bytes + write.Size));
  }

  // Each key the update took reaches the stream, those of no write as an update that writes
  // nothing.
  void Finish(uint64_t address) {
    while (m_Next < m_Keys.size()) {
      WaitFor(address, {});
    }
  }

private:
  // Gives the layers `command`, a write the application did not call, and the marker of where
  // it returned if it blocks.
  template <typename CommandT>
  void Give(CommandT& command, std::vector<uint8_t> data) {
    UpdateHandle(m_Manager, command.m_command_queue);
    command.m_ptr.InHostMemory = true;
    command.m_ptr.Data = std::move(data);
    command.m_Return.Value = CL_SUCCESS;
    command.m_event.Capture(nullptr, 0);
    const UpdateDelivery delivery;
    GiveToLayers(m_Manager, command);
    if (m_Blocking != CL_FALSE) {
      m_Manager.RecordBlockingCallReturned(command, NextKey());
    }
  }

  CaptureManager& m_Manager;
  std::vector<uint64_t> m_Keys;
  size_t m_Next{};
  cl_command_queue m_Queue{};
  cl_bool m_Blocking{};
};

// A queue or a memory object the recorder created, released with it.
struct ProbeQueue {
  cl_command_queue Handle{};
  ~ProbeQueue() {
    if (Handle != nullptr) {
      g_DispatchTable.clReleaseCommandQueue.load(std::memory_order_acquire)(Handle);
    }
  }
};
struct ProbeCopy {
  cl_mem Handle{};
  ~ProbeCopy() {
    if (Handle != nullptr) {
      g_DispatchTable.clReleaseMemObject.load(std::memory_order_acquire)(Handle);
    }
  }
};

[[noreturn]] void ThrowUnread(const HostPtrObjectService::Memory& memory,
                              const char* call,
                              cl_int error) {
  throw std::runtime_error("The OpenCL recorder could not read the memory object O" +
                           std::to_string(memory.Root) +
                           ", created with CL_MEM_USE_HOST_PTR, to tell whether the device sees "
                           "what the host wrote to its memory: " +
                           call + " failed with " + std::to_string(error) + ".");
}

// Makes `copy` a new image of `context`, of the format of the image of `memory`, that holds the
// pixels `write` covers, copied on `queue`.
void CopyImage(const HostPtrObjectService::Memory& memory,
               cl_context context,
               cl_command_queue queue,
               const HostImageWrite& write,
               ProbeCopy& copy) {
  cl_image_format format{};
  cl_int error = g_DispatchTable.clGetImageInfo.load(std::memory_order_acquire)(
      memory.Handle, CL_IMAGE_FORMAT, sizeof(format), &format, nullptr);
  if (error != CL_SUCCESS) {
    ThrowUnread(memory, "clGetImageInfo", error);
  }
  cl_image_desc desc{};
  desc.image_type = memory.Image->Type == CL_MEM_OBJECT_IMAGE1D_BUFFER ? CL_MEM_OBJECT_IMAGE1D
                                                                       : memory.Image->Type;
  desc.image_width = write.Region[0];
  switch (desc.image_type) {
  case CL_MEM_OBJECT_IMAGE1D_ARRAY:
    desc.image_array_size = write.Region[1];
    break;
  case CL_MEM_OBJECT_IMAGE2D:
    desc.image_height = write.Region[1];
    break;
  case CL_MEM_OBJECT_IMAGE2D_ARRAY:
    desc.image_height = write.Region[1];
    desc.image_array_size = write.Region[2];
    break;
  case CL_MEM_OBJECT_IMAGE3D:
    desc.image_height = write.Region[1];
    desc.image_depth = write.Region[2];
    break;
  default:
    break;
  }
  copy.Handle = g_DispatchTable.clCreateImage.load(std::memory_order_acquire)(
      context, CL_MEM_READ_WRITE, &format, &desc, nullptr, &error);
  if (copy.Handle == nullptr) {
    ThrowUnread(memory, "clCreateImage", error);
  }
  const size_t origin[3]{};
  error = g_DispatchTable.clEnqueueCopyImage.load(std::memory_order_acquire)(
      queue, memory.Handle, copy.Handle, write.Origin.data(), origin, write.Region.data(), 0,
      nullptr, nullptr);
  if (error != CL_SUCCESS) {
    ThrowUnread(memory, "clEnqueueCopyImage", error);
  }
}

cl_context ContextOf(cl_mem object) {
  cl_context context = nullptr;
  g_DispatchTable.clGetMemObjectInfo.load(std::memory_order_acquire)(
      object, CL_MEM_CONTEXT, sizeof(context), &context, nullptr);
  return context;
}

cl_context ContextOfKernel(cl_kernel kernel) {
  cl_context context = nullptr;
  g_DispatchTable.clGetKernelInfo.load(std::memory_order_acquire)(
      kernel, CL_KERNEL_CONTEXT, sizeof(context), &context, nullptr);
  return context;
}

cl_mem_flags FlagsOf(cl_mem object) {
  cl_mem_flags flags = 0;
  g_DispatchTable.clGetMemObjectInfo.load(std::memory_order_acquire)(
      object, CL_MEM_FLAGS, sizeof(flags), &flags, nullptr);
  return flags;
}

// Whether the device of `queue` holds in the memory object of `memory` the bytes the host wrote
// to all `regions` of its memory. A device that uses the memory of the host does; one that works
// on a copy holds them only where a command such as an unmap copied them, so only bytes that
// differ tell that it works on a copy, and they are compared for each update. The object is read
// on a queue of the recorder, which waits for no command of the application; one the host may not
// read through commands (CL_MEM_HOST_WRITE_ONLY, CL_MEM_HOST_NO_ACCESS) is copied first.
bool DeviceSees(const HostPtrObjectService::Memory& memory,
                const std::vector<UsmMemoryService::Update::Region>& regions,
                cl_command_queue queue) {
  const auto getQueueInfo = g_DispatchTable.clGetCommandQueueInfo.load(std::memory_order_acquire);
  cl_context context = nullptr;
  cl_device_id device = nullptr;
  getQueueInfo(queue, CL_QUEUE_CONTEXT, sizeof(context), &context, nullptr);
  getQueueInfo(queue, CL_QUEUE_DEVICE, sizeof(device), &device, nullptr);
  const bool readable =
      (FlagsOf(memory.Handle) & (CL_MEM_HOST_WRITE_ONLY | CL_MEM_HOST_NO_ACCESS)) == 0;
  cl_int error = CL_SUCCESS;
  ProbeQueue probe;
  probe.Handle = g_DispatchTable.clCreateCommandQueue.load(std::memory_order_acquire)(
      context, device, 0, &error);
  if (probe.Handle == nullptr) {
    ThrowUnread(memory, "clCreateCommandQueue", error);
  }
  for (const auto& region : regions) {
    ProbeCopy copy;
    std::vector<uint8_t> read;
    const uint8_t* written = nullptr;
    if (!memory.Image) {
      read.resize(region.Data.size());
      written = region.Data.data();
      size_t offset = static_cast<size_t>(region.Offset);
      if (!readable) {
        copy.Handle = g_DispatchTable.clCreateBuffer.load(std::memory_order_acquire)(
            context, CL_MEM_READ_WRITE, read.size(), nullptr, &error);
        if (copy.Handle == nullptr) {
          ThrowUnread(memory, "clCreateBuffer", error);
        }
        error = g_DispatchTable.clEnqueueCopyBuffer.load(std::memory_order_acquire)(
            probe.Handle, memory.Handle, copy.Handle, offset, 0, read.size(), 0, nullptr, nullptr);
        if (error != CL_SUCCESS) {
          ThrowUnread(memory, "clEnqueueCopyBuffer", error);
        }
        offset = 0;
      }
      error = g_DispatchTable.clEnqueueReadBuffer.load(std::memory_order_acquire)(
          probe.Handle, readable ? memory.Handle : copy.Handle, CL_TRUE, offset, read.size(),
          read.data(), 0, nullptr, nullptr);
      if (error != CL_SUCCESS) {
        ThrowUnread(memory, "clEnqueueReadBuffer", error);
      }
    } else {
      const auto write = CoveringImageWrite(*memory.Image, region.Offset, region.Data.size());
      if (!write) {
        continue;
      }
      // The ends of rows beyond their last pixel are not read; they keep the bytes of the host.
      written = static_cast<const uint8_t*>(PointerTo(memory.Address + write->Offset));
      read.assign(written, written + write->Size);
      const size_t start[3]{};
      if (!readable) {
        CopyImage(memory, context, probe.Handle, *write, copy);
      }
      error = g_DispatchTable.clEnqueueReadImage.load(std::memory_order_acquire)(
          probe.Handle, readable ? memory.Handle : copy.Handle, CL_TRUE,
          readable ? write->Origin.data() : start, write->Region.data(), write->RowPitch,
          write->SlicePitch, read.data(), 0, nullptr, nullptr);
      if (error != CL_SUCCESS) {
        ThrowUnread(memory, "clEnqueueReadImage", error);
      }
    }
    if (!std::equal(read.begin(), read.end(), written)) {
      return false;
    }
  }
  return true;
}

} // namespace

void CheckHostPtrOfKernel(const char* command, cl_command_queue queue, cl_kernel kernel) {
  auto& objects = HostPtrObjectService::Get();
  if (!objects.HasObjects() || kernel == nullptr) {
    return;
  }
  const auto kernelObjects = objects.KernelObjects(HandleMapService::Get().TryGetKey(kernel));
  if (kernelObjects.empty() || !QueueOfContext(queue, ContextOfKernel(kernel))) {
    return;
  }
  for (const GITSKey object : kernelObjects) {
    Check(command, object);
  }
}

void CaptureHostPtrOf(const char* command, cl_command_queue queue, cl_mem memObject) {
  auto& objects = HostPtrObjectService::Get();
  if (!objects.HasObjects()) {
    return;
  }
  const GITSKey object = KeyOf(memObject);
  const auto memory = objects.Find(object);
  if (!memory || !QueueOfContext(queue, ContextOf(memObject))) {
    return;
  }
  if (memory->Followed) {
    // The memory of memory objects takes no reservation (see UsmMemoryService::ResolveAt).
    static_cast<void>(CaptureUsmAt(PointerTo(memory->Address), queue));
  } else {
    Check(command, object);
  }
}

void CheckHostPtrOf(const char* command, cl_command_queue queue, cl_mem memObject) {
  auto& objects = HostPtrObjectService::Get();
  if (!objects.HasObjects()) {
    return;
  }
  const GITSKey object = KeyOf(memObject);
  if (objects.Find(object) && QueueOfContext(queue, ContextOf(memObject))) {
    Check(command, object);
  }
}

void CaptureHostPtrOfEach(const char* command,
                          cl_command_queue queue,
                          cl_uint count,
                          const cl_mem* memObjects) {
  if (!HostPtrObjectService::Get().HasObjects() || memObjects == nullptr) {
    return;
  }
  for (cl_uint i = 0; i < count; ++i) {
    CaptureHostPtrOf(command, queue, memObjects[i]);
  }
}

void RecordMemObjectUpdate(UsmMemoryService::Update update, cl_command_queue queue) {
  const auto memory = HostPtrObjectService::Get().Find(update.MemObject);
  if (!memory || !memory->Followed || queue == nullptr) {
    throw std::runtime_error("The OpenCL recorder found what the host wrote to the memory of the "
                             "memory object O" +
                             std::to_string(update.MemObject) +
                             " without a queue to write it on or without the object.");
  }
  UpdateWriter writer(update, queue);
  if (!update.Events.empty()) {
    writer.WaitFor(update.Address, std::move(update.Events));
  }
  if (!DeviceSees(*memory, update.Regions, queue)) {
    if (const auto forgotten =
            HostPtrObjectService::Get().DeviceIgnoresHostWrites(update.MemObject)) {
      UsmMemoryService::Get().Freed(forgotten->Address, forgotten->Allocation);
    }
    LOG_WARNING << "The device does not see what the host wrote to the memory of the memory "
                   "object O"
                << update.MemObject
                << ", created with CL_MEM_USE_HOST_PTR, without a command such as a write or "
                   "a map: the driver uses a copy of the memory. As the device does not see "
                   "it, the OpenCL recorder does not record what the host writes to the "
                   "memory.";
    writer.Finish(update.Address);
    return;
  }
  if ((FlagsOf(memory->Handle) & (CL_MEM_HOST_READ_ONLY | CL_MEM_HOST_NO_ACCESS)) != 0) {
    const std::string object = "O" + std::to_string(update.MemObject);
    RefuseForStream("the command that uses the memory object " + object,
                    "The host wrote to the memory of the memory object " + object +
                        ", created with CL_MEM_USE_HOST_PTR, without a command, and the device "
                        "sees what it wrote. The object has CL_MEM_HOST_READ_ONLY or "
                        "CL_MEM_HOST_NO_ACCESS, so the stream cannot write what the host wrote "
                        "to it. The OpenCL recorder does not support host writes to such objects.",
                    GIVEN_TO_LAYERS_AS_USUAL);
  }
  if (!memory->Image) {
    for (auto& region : update.Regions) {
      writer.WriteBuffer(memory->Handle, region.Offset, std::move(region.Data));
    }
    writer.Finish(update.Address);
    return;
  }
  // The rows or slices of regions that touch the same ones are written once.
  std::optional<HostImageWrite> pending;
  uint64_t start = 0;
  for (const auto& region : update.Regions) {
    const auto write = CoveringImageWrite(*memory->Image, region.Offset, region.Data.size());
    if (!write) {
      continue;
    }
    if (pending && write->Offset < pending->Offset + pending->Size) {
      pending = CoveringImageWrite(*memory->Image, start,
                                   static_cast<size_t>(region.Offset + region.Data.size() - start));
      continue;
    }
    if (pending) {
      writer.WriteImage(memory->Handle, memory->Address, *pending);
    }
    pending = write;
    start = region.Offset;
  }
  if (pending) {
    writer.WriteImage(memory->Handle, memory->Address, *pending);
  }
  writer.Finish(update.Address);
}

bool RecordsMemObjectUpdate() {
  return t_RecordsUpdate;
}

std::unique_ptr<Layer> CreateHostPtrMemoryLayer() {
  return std::make_unique<HostPtrMemoryLayer>();
}

} // namespace gits::opencl
