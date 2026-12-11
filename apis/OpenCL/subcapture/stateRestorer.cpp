// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "stateRestorer.h"

#include "clDispatchAuto.h"
#include "commandCodersAuto.h"
#include "commandId.h"
#include "commandsCustom.h"
#include "configurator.h"
#include "crossApiObjects.h"
#include "handleMapService.h"
#include "handleTypeIndexAuto.h"
#include "log.h"
#include "subcaptureSession.h"
#include "svmService.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <optional>
#include <set>
#include <stdexcept>
#include <string>
#include <vector>

namespace gits::opencl {

namespace {

constexpr size_t QUEUE = HandleTypeIndex<cl_command_queue>();
constexpr size_t MEM = HandleTypeIndex<cl_mem>();
constexpr size_t EVENT = HandleTypeIndex<cl_event>();
constexpr size_t SEMAPHORE = HandleTypeIndex<cl_semaphore_khr>();

// Whether `key` is an object the stream created that the application holds.
bool IsLive(const StateTracker& tracker, GITSKey key) {
  const StateTracker::Object* object = tracker.Find(key);
  return object != nullptr && object->IsLive();
}

// The first of the queues `queues` of the context `context`; 0 for none.
GITSKey ContextQueue(const StateTracker& tracker,
                     const std::vector<GITSKey>& queues,
                     GITSKey context) {
  for (const GITSKey queue : queues) {
    if (tracker.Find(queue)->Context == context) {
      return queue;
    }
  }
  return 0;
}

// A command of the stream as it holds it.
class StreamBytesSerializer : public stream::CommandSerializer {
public:
  explicit StreamBytesSerializer(const StreamCommand& command) : m_Id(command.Id) {
    m_DataSize = command.Data.size();
    m_Data.reset(new char[command.Data.size()]);
    std::memcpy(m_Data.get(), command.Data.data(), command.Data.size());
  }

  unsigned Id() const override {
    return static_cast<unsigned>(m_Id);
  }

private:
  CommandId m_Id;
};

// A marker that the commands of the streams of all APIs share.
class MarkerSerializer : public stream::CommandSerializer {
public:
  explicit MarkerSerializer(stream::CommonCommandId id) : m_Id(id) {}

  unsigned Id() const override {
    return static_cast<unsigned>(m_Id);
  }

private:
  stream::CommonCommandId m_Id;
};

// A command the state restore synthesizes.
template <typename CommandT>
class Serializer : public stream::CommandSerializer {
public:
  explicit Serializer(const CommandT& command) : m_Id(command.GetId()) {
    m_DataSize = GetSize(command);
    m_Data.reset(new char[static_cast<size_t>(m_DataSize)]);
    Encode(command, m_Data.get());
  }

  unsigned Id() const override {
    return static_cast<unsigned>(m_Id);
  }

private:
  CommandId m_Id;
};

class Writer {
public:
  explicit Writer(uint32_t threadId) : m_ThreadId(threadId) {}

  template <typename CommandT>
  void Write(CommandT& command) {
    command.m_ThreadId = m_ThreadId;
    WriteOnItsThread(command);
  }

  template <typename CommandT>
  void WriteOnItsThread(CommandT& command) {
    command.m_Key = m_Session.CreateStateRestoreKey();
    m_Session.Record(Serializer<CommandT>(command));
  }

  GITSKey CreateObjectKey() {
    return m_Session.CreateStateRestoreObjectKey();
  }

  // The commands enqueued on `queue` complete before the commands after it run.
  void Finish(GITSKey queue) {
    clFinishCommand finish;
    finish.m_command_queue.Key = queue;
    Write(finish);
    Returned(finish.m_Key);
  }

  // The blocking call `key` written before returns: the replay waits for it here.
  void Returned(GITSKey key) {
    BlockingCallReturnedCommand returned(m_ThreadId, key);
    WriteOnItsThread(returned);
  }

  // A reference of the application to the object `key` of the type `type`.
  void Reference(size_t type, GITSKey key, bool release);

private:
  stream::SubcaptureSession& m_Session{stream::SubcaptureSession::Get()};
  uint32_t m_ThreadId;
};

template <typename RetainT, typename ReleaseT, typename T>
void WriteReference(Writer& writer,
                    HandleArgument<T> RetainT::*retained,
                    HandleArgument<T> ReleaseT::*released,
                    GITSKey key,
                    bool release) {
  if (release) {
    ReleaseT command;
    (command.*released).Key = key;
    writer.Write(command);
  } else {
    RetainT command;
    (command.*retained).Key = key;
    writer.Write(command);
  }
}

void Writer::Reference(size_t type, GITSKey key, bool release) {
  switch (type) {
  case HandleTypeIndex<cl_context>():
    WriteReference(*this, &clRetainContextCommand::m_context, &clReleaseContextCommand::m_context,
                   key, release);
    break;
  case HandleTypeIndex<cl_command_queue>():
    WriteReference(*this, &clRetainCommandQueueCommand::m_command_queue,
                   &clReleaseCommandQueueCommand::m_command_queue, key, release);
    break;
  case HandleTypeIndex<cl_mem>():
    WriteReference(*this, &clRetainMemObjectCommand::m_memobj, &clReleaseMemObjectCommand::m_memobj,
                   key, release);
    break;
  case HandleTypeIndex<cl_program>():
    WriteReference(*this, &clRetainProgramCommand::m_program, &clReleaseProgramCommand::m_program,
                   key, release);
    break;
  case HandleTypeIndex<cl_kernel>():
    WriteReference(*this, &clRetainKernelCommand::m_kernel, &clReleaseKernelCommand::m_kernel, key,
                   release);
    break;
  case HandleTypeIndex<cl_event>():
    WriteReference(*this, &clRetainEventCommand::m_event, &clReleaseEventCommand::m_event, key,
                   release);
    break;
  case HandleTypeIndex<cl_sampler>():
    WriteReference(*this, &clRetainSamplerCommand::m_sampler, &clReleaseSamplerCommand::m_sampler,
                   key, release);
    break;
  case HandleTypeIndex<cl_device_id>():
    WriteReference(*this, &clRetainDeviceCommand::m_device, &clReleaseDeviceCommand::m_device, key,
                   release);
    break;
  case HandleTypeIndex<cl_semaphore_khr>():
    WriteReference(*this, &clRetainSemaphoreKHRCommand::m_sema_object,
                   &clReleaseSemaphoreKHRCommand::m_sema_object, key, release);
    break;
  default:
    throw std::runtime_error("Subcapture: the references of the OpenCL object " +
                             std::to_string(key) + " cannot be restored.");
  }
}

void Check(cl_int result, const char* call, GITSKey key) {
  if (result != CL_SUCCESS) {
    throw std::runtime_error(
        std::string("Subcapture: ") + call + " returned " + std::to_string(result) +
        " in the state restore of the memory object " + std::to_string(key) + ".");
  }
}

template <typename T>
T MemInfo(cl_mem memory, cl_mem_info name, GITSKey key) {
  T value{};
  Check(g_DispatchTable.clGetMemObjectInfo.load(std::memory_order_acquire)(
            memory, name, sizeof(value), &value, nullptr),
        "clGetMemObjectInfo", key);
  return value;
}

// The bytes of the buffer `key` as the replay holds them, read on `queue`. A buffer the host
// may not read is copied to a buffer of the replay first.
std::vector<uint8_t> ReadBack(cl_mem buffer, cl_command_queue queue, size_t size, GITSKey key) {
  const auto& dispatch = g_DispatchTable;
  std::vector<uint8_t> data(size);
  cl_mem source = buffer;
  const auto flags = MemInfo<cl_mem_flags>(buffer, CL_MEM_FLAGS, key);
  if ((flags & (CL_MEM_HOST_NO_ACCESS | CL_MEM_HOST_WRITE_ONLY)) != 0) {
    cl_int result = CL_SUCCESS;
    source = dispatch.clCreateBuffer.load(std::memory_order_acquire)(
        MemInfo<cl_context>(buffer, CL_MEM_CONTEXT, key), CL_MEM_READ_WRITE, size, nullptr,
        &result);
    Check(result, "clCreateBuffer", key);
    result = dispatch.clEnqueueCopyBuffer.load(std::memory_order_acquire)(
        queue, buffer, source, 0, 0, size, 0, nullptr, nullptr);
    if (result != CL_SUCCESS) {
      dispatch.clReleaseMemObject.load(std::memory_order_acquire)(source);
    }
    Check(result, "clEnqueueCopyBuffer", key);
  }
  const cl_int result = dispatch.clEnqueueReadBuffer.load(std::memory_order_acquire)(
      queue, source, CL_TRUE, 0, size, data.data(), 0, nullptr, nullptr);
  if (source != buffer) {
    dispatch.clReleaseMemObject.load(std::memory_order_acquire)(source);
  }
  Check(result, "clEnqueueReadBuffer", key);
  return data;
}

// The whole of an image, which the state restore reads back and writes packed tightly.
struct ImageRegion {
  size_t Region[3]{1, 1, 1};
  size_t Size{};
};

size_t ImageInfo(cl_mem image, cl_image_info name, GITSKey key) {
  size_t value{};
  Check(g_DispatchTable.clGetImageInfo.load(std::memory_order_acquire)(image, name, sizeof(value),
                                                                       &value, nullptr),
        "clGetImageInfo", key);
  return value;
}

// None for an image whose contents are not its own, such as an image of a buffer.
std::optional<ImageRegion> WholeImage(cl_mem image, cl_mem_object_type type, GITSKey key) {
  cl_uint mipLevels{};
  if (g_DispatchTable.clGetImageInfo.load(std::memory_order_acquire)(
          image, CL_IMAGE_NUM_MIP_LEVELS, sizeof(mipLevels), &mipLevels, nullptr) == CL_SUCCESS &&
      mipLevels > 1) {
    throw std::runtime_error("Subcapture: the contents of the image " + std::to_string(key) +
                             " cannot be restored: the state restore of images with mip levels "
                             "is not supported yet. Subcapture a range that starts before the "
                             "image was created.");
  }
  ImageRegion whole;
  const size_t width = ImageInfo(image, CL_IMAGE_WIDTH, key);
  const size_t height = std::max<size_t>(ImageInfo(image, CL_IMAGE_HEIGHT, key), 1);
  const size_t depth = std::max<size_t>(ImageInfo(image, CL_IMAGE_DEPTH, key), 1);
  const size_t arraySize = std::max<size_t>(ImageInfo(image, CL_IMAGE_ARRAY_SIZE, key), 1);
  switch (type) {
  case CL_MEM_OBJECT_IMAGE1D:
    whole.Region[0] = width;
    break;
  case CL_MEM_OBJECT_IMAGE1D_ARRAY:
    whole.Region[0] = width;
    whole.Region[1] = arraySize;
    break;
  case CL_MEM_OBJECT_IMAGE2D:
    whole.Region[0] = width;
    whole.Region[1] = height;
    break;
  case CL_MEM_OBJECT_IMAGE2D_ARRAY:
    whole.Region[0] = width;
    whole.Region[1] = height;
    whole.Region[2] = arraySize;
    break;
  case CL_MEM_OBJECT_IMAGE3D:
    whole.Region[0] = width;
    whole.Region[1] = height;
    whole.Region[2] = depth;
    break;
  default:
    return std::nullopt;
  }
  whole.Size = ImageInfo(image, CL_IMAGE_ELEMENT_SIZE, key) * whole.Region[0] * whole.Region[1] *
               whole.Region[2];
  return whole;
}

// The pixels of the image `key` as the replay holds them, packed tightly, read on `queue`. An
// image the host may not read is copied to a buffer of the replay first.
std::vector<uint8_t> ReadBackImage(cl_mem image,
                                   cl_command_queue queue,
                                   const ImageRegion& whole,
                                   GITSKey key) {
  const auto& dispatch = g_DispatchTable;
  std::vector<uint8_t> data(whole.Size);
  const size_t origin[3]{};
  const auto flags = MemInfo<cl_mem_flags>(image, CL_MEM_FLAGS, key);
  if ((flags & (CL_MEM_HOST_NO_ACCESS | CL_MEM_HOST_WRITE_ONLY)) == 0) {
    Check(dispatch.clEnqueueReadImage.load(std::memory_order_acquire)(
              queue, image, CL_TRUE, origin, whole.Region, 0, 0, data.data(), 0, nullptr, nullptr),
          "clEnqueueReadImage", key);
    return data;
  }
  cl_int result = CL_SUCCESS;
  cl_mem staging = dispatch.clCreateBuffer.load(std::memory_order_acquire)(
      MemInfo<cl_context>(image, CL_MEM_CONTEXT, key), CL_MEM_READ_WRITE, whole.Size, nullptr,
      &result);
  Check(result, "clCreateBuffer", key);
  result = dispatch.clEnqueueCopyImageToBuffer.load(std::memory_order_acquire)(
      queue, image, staging, origin, whole.Region, 0, 0, nullptr, nullptr);
  if (result == CL_SUCCESS) {
    result = dispatch.clEnqueueReadBuffer.load(std::memory_order_acquire)(
        queue, staging, CL_TRUE, 0, whole.Size, data.data(), 0, nullptr, nullptr);
  }
  dispatch.clReleaseMemObject.load(std::memory_order_acquire)(staging);
  Check(result, "clEnqueueCopyImageToBuffer", key);
  return data;
}

std::string Hex(uint64_t value) {
  char text[19]{};
  std::snprintf(text, sizeof(text), "0x%llx", static_cast<unsigned long long>(value));
  return text;
}

// Gives the addresses of the allocations in `data`, read from `source`, the values the stream
// holds, which the player translates when it writes the data (see svmService.h).
void ToStreamAddresses(std::vector<uint8_t>& data, const void* source) {
  if (Configurator::Get().opencl.player.translateStoredSvmAddresses) {
    SvmService::Get().RecordedAddresses(data.data(), data.size(), source);
  }
}

// The bytes of an allocation as the replay holds them, read on `queue`.
std::vector<uint8_t> ReadBackAllocation(uint64_t address,
                                        const StateTracker::Allocation& allocation,
                                        cl_command_queue queue) {
  void* replayed = SvmService::Get().Find(address);
  if (replayed == nullptr) {
    throw std::runtime_error("Subcapture: the replay has no allocation for the address " +
                             Hex(address) +
                             " of the stream, so the state restore cannot read its contents.");
  }
  std::vector<uint8_t> data(allocation.Size);
  const bool svm = allocation.AllocatedBy->Id == CommandId::ID_CLSVMALLOC;
  cl_int result = CL_SUCCESS;
  if (svm) {
    result = g_DispatchTable.clEnqueueSVMMemcpy.load(std::memory_order_acquire)(
        queue, CL_TRUE, data.data(), replayed, data.size(), 0, nullptr, nullptr);
  } else {
    const auto memcpy = g_DispatchTable.clEnqueueMemcpyINTEL.load(std::memory_order_acquire);
    result = memcpy == nullptr
                 ? CL_INVALID_OPERATION
                 : memcpy(queue, CL_TRUE, data.data(), replayed, data.size(), 0, nullptr, nullptr);
  }
  if (result != CL_SUCCESS) {
    throw std::runtime_error(std::string("Subcapture: ") +
                             (svm ? "clEnqueueSVMMemcpy" : "clEnqueueMemcpyINTEL") + " returned " +
                             std::to_string(result) +
                             " while the state restore read back the allocation at the address " +
                             Hex(address) + " of the stream.");
  }
  ToStreamAddresses(data, replayed);
  return data;
}

// Writes `data` to the allocation `address` from the memory of the host, on `queue`.
template <typename CopyT>
void WriteAllocation(Writer& writer, uint64_t address, GITSKey queue, std::vector<uint8_t> data) {
  CopyT copy;
  copy.m_command_queue.Key = queue;
  copy.m_dst_ptr.Value = address;
  copy.m_size.Value = data.size();
  copy.m_src_ptr.Data = std::move(data);
  copy.m_src_ptr.InHostMemory = true;
  copy.m_src_ptr.Value = reinterpret_cast<uintptr_t>(copy.m_src_ptr.Data.data());
  writer.Write(copy);
}

// A buffer of the subcapture that holds `data`, from which the restore copies contents.
GITSKey WriteStaging(Writer& writer, GITSKey context, std::vector<uint8_t> data) {
  clCreateBufferCommand staging;
  staging.m_context.Key = context;
  staging.m_flags.Value = CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR;
  staging.m_size.Value = data.size();
  staging.m_host_ptr.Data = std::move(data);
  staging.m_host_ptr.InHostMemory = true;
  staging.m_host_ptr.Value = reinterpret_cast<uintptr_t>(staging.m_host_ptr.Data.data());
  staging.m_Return.Key = writer.CreateObjectKey();
  writer.Write(staging);
  return staging.m_Return.Key;
}

// Maps the region `region` of the memory object again, as the application mapped it, but
// blocking and after no events, on `queue`.
template <typename MapT>
void WriteMap(Writer& writer, const StateTracker::MappedRegion& region, GITSKey queue) {
  MapT map = static_cast<const MapT&>(*region.Map);
  map.m_command_queue.Key = queue;
  map.m_blocking_map.Value = CL_TRUE;
  map.m_num_events_in_wait_list.Value = 0;
  map.m_event_wait_list = {};
  map.m_event = {};
  writer.Write(map);
  writer.Returned(map.m_Key);
}

// The semaphores whose payloads are signaled where the range starts that the application still
// accesses, by a semaphore it holds, each payload by the semaphore that holds it.
std::vector<GITSKey> SignaledSemaphores(const StateTracker& tracker) {
  std::set<GITSKey> signaled;
  for (const GITSKey key : tracker.Live(SEMAPHORE)) {
    const GITSKey owner = tracker.PayloadOwner(key);
    if (owner != 0 && tracker.Find(owner)->Signaled) {
      signaled.insert(owner);
    }
  }
  return {signaled.begin(), signaled.end()};
}

// The queue the state restore signals the semaphore `key` on: the one that last signaled it, or
// else one of its context; 0 for none.
GITSKey SignalQueue(const StateTracker& tracker, GITSKey key) {
  const StateTracker::Object& semaphore = *tracker.Find(key);
  if (IsLive(tracker, semaphore.Queue)) {
    return semaphore.Queue;
  }
  return ContextQueue(tracker, tracker.Live(QUEUE), semaphore.Context);
}

const char* GlKindName(uint32_t kind) {
  switch (static_cast<stream::OpenGLObjectKind>(kind)) {
  case stream::OpenGLObjectKind::Buffer:
    return "buffer";
  case stream::OpenGLObjectKind::Texture:
    return "texture";
  default:
    return "renderbuffer";
  }
}

// Throws for a memory object made of an object of OpenGL that the OpenGL state restore does not
// restore with its contents.
void CheckGlObject(GITSKey key, const StateTracker::Object& object) {
  const std::string made = "Subcapture: the memory object " + std::to_string(key) +
                           " is made of the OpenGL " + GlKindName(object.GlObject.Kind) + " ";
  if (object.GlObject.Key == 0) {
    throw std::runtime_error(made + "that the recorder of OpenGL did not record, so the "
                                    "subcapture cannot restore it.");
  }
  const std::string glObject = std::to_string(object.GlObject.Key);
  if (const std::string* reason =
          stream::SubcaptureSession::Get().ObjectNotRestored(object.GlObject)) {
    throw std::runtime_error(made + glObject +
                             ", which the subcapture does not restore: " + *reason + ".");
  }
  if (stream::CrossApiObjectRegistry::Get().GetReplayedObject(object.GlObject) == 0) {
    throw std::runtime_error(
        made + glObject +
        ", which the OpenGL replay does not have where the range starts, as the application "
        "deleted it, so the subcapture cannot restore it. Subcapture a range that starts "
        "before the deletion.");
  }
}

// Throws for a memory object made of imported memory whose contents the exporting API does not
// restore; requires those it restores.
void CheckImportedMemory(GITSKey key, const StateTracker::Object& object) {
  auto& session = stream::SubcaptureSession::Get();
  const std::string memory = "Subcapture: the memory object " + std::to_string(key) +
                             " imports the memory that the command " +
                             std::to_string(object.ImportedExport) + " exported";
  if (!session.IsExportRestored(object.ImportedExport)) {
    throw std::runtime_error(memory +
                             ", and the subcapture does not export it again, as the object it "
                             "was exported from was destroyed before the range. Subcapture a "
                             "range that starts before that object is destroyed.");
  }
  if (const std::string* reason = session.ContentsNotRestored(object.ImportedExport)) {
    throw std::runtime_error(memory + ", whose contents the subcapture cannot restore: " + *reason +
                             ".");
  }
  const stream::RestoredContents* contents = session.GetRestoredContents(object.ImportedExport);
  if (contents == nullptr) {
    throw std::runtime_error(memory + ", and the subcapture does not restore its contents.");
  }
  cl_mem handle = HandleMapService::Get().GetHandle<cl_mem>(key);
  const stream::ContentRange range =
      MemInfo<cl_mem_object_type>(handle, CL_MEM_TYPE, key) == CL_MEM_OBJECT_BUFFER
          ? stream::ContentRange{0, MemInfo<size_t>(handle, CL_MEM_SIZE, key)}
          : stream::TextureRange(*contents, 0);
  if (const std::vector<stream::ContentRange> gaps = stream::UnrestoredRanges(*contents, range);
      !gaps.empty()) {
    const stream::ContentRange& unrestored = gaps.front();
    throw std::runtime_error(memory + ", at bytes " + std::to_string(range.Offset) + " to " +
                             std::to_string(range.Offset + range.Size) +
                             ", and the subcapture does not restore the contents of bytes " +
                             std::to_string(unrestored.Offset) + " to " +
                             std::to_string(unrestored.Offset + unrestored.Size) +
                             ": no resource of the exporting API whose contents the subcapture "
                             "reads back covers them.");
  }
  session.RequireContents(object.ImportedExport, range);
}

// Acquires the memory object `key` on `queue`.
template <typename AcquireT>
void WriteAcquire(Writer& writer, GITSKey queue, GITSKey key) {
  AcquireT acquire;
  acquire.m_command_queue.Key = queue;
  if constexpr (requires { acquire.m_num_objects; }) {
    acquire.m_num_objects.Value = 1;
  } else {
    acquire.m_num_mem_objects.Value = 1;
  }
  acquire.m_mem_objects.Key = {key};
  acquire.m_mem_objects.HasValue = true;
  writer.Write(acquire);
}

} // namespace

void CheckRestorable(const StateTracker& tracker) {
  if (const std::vector<GITSKey> pending = tracker.PendingUserEvents(); !pending.empty()) {
    throw std::runtime_error(
        "Subcapture: the range starts while the command " +
        std::to_string(tracker.Find(pending.front())->WaitedBy) +
        ", enqueued before it, waits for the user event " + std::to_string(pending.front()) +
        ", whose status the application had not set, so the queues cannot finish for the "
        "state restore. Subcapture a range that starts after the application set it, or "
        "before that command.");
  }
  const std::vector<GITSKey> queues = tracker.Live(QUEUE);
  for (const auto& [address, allocation] : tracker.Allocations()) {
    if (allocation.Size != 0 && ContextQueue(tracker, queues, allocation.Context) == 0) {
      throw std::runtime_error(
          "Subcapture: the contents of the allocation at the address " + Hex(address) +
          " of the stream cannot be restored, as its context " +
          std::to_string(allocation.Context) +
          " has no command queue when the range starts. Subcapture a range that starts where "
          "the context has one.");
    }
  }
  for (const GITSKey key : tracker.Mapped()) {
    if (!tracker.Find(key)->IsLive()) {
      throw std::runtime_error(
          "Subcapture: the range starts while regions of the memory object " + std::to_string(key) +
          " are mapped, which the application released. Subcapture a range that starts after "
          "the application unmapped them.");
    }
  }
  for (const GITSKey key : tracker.Acquired()) {
    if (!IsLive(tracker, tracker.Find(key)->AcquiredOn)) {
      throw std::runtime_error(
          "Subcapture: the range starts while the memory object " + std::to_string(key) +
          " is acquired by the command queue " + std::to_string(tracker.Find(key)->AcquiredOn) +
          ", which the application released, so the state restore cannot acquire it again. "
          "Subcapture a range that starts where it is released.");
    }
  }
  for (const GITSKey key : SignaledSemaphores(tracker)) {
    if (SignalQueue(tracker, key) == 0) {
      throw std::runtime_error(
          "Subcapture: the range starts while the semaphore " + std::to_string(key) +
          " is signaled, and its context " + std::to_string(tracker.Find(key)->Context) +
          " has no command queue to signal it on in the state restore. Subcapture a range that "
          "starts where the context has one.");
    }
  }
  for (const GITSKey key : tracker.Live(EVENT)) {
    const StateTracker::Object& event = *tracker.Find(key);
    if (!event.UserEvent && !IsLive(tracker, event.Queue) && event.Context == 0) {
      throw std::runtime_error("Subcapture: the context of the event " + std::to_string(key) +
                               " is not known, so the state restore cannot create it.");
    }
  }
}

void CheckSharedRestorable(const StateTracker& tracker) {
  const auto& session = stream::SubcaptureSession::Get();
  const StateTracker::RestorePlan plan = tracker.Plan();
  std::vector<GITSKey> objects = plan.Live;
  objects.insert(objects.end(), plan.Released.begin(), plan.Released.end());
  std::sort(objects.begin(), objects.end());
  for (const GITSKey key : objects) {
    const StateTracker::Object& object = *tracker.Find(key);
    if (object.GlObject.Api != stream::StreamHeader::Api::API_NOT_SET) {
      CheckGlObject(key, object);
    } else if (object.Type == MEM && object.ImportedExport != 0) {
      CheckImportedMemory(key, object);
    } else if (object.Type == SEMAPHORE && object.ImportedExport != 0 &&
               tracker.PayloadOwner(key) == 0 && !session.IsExportRestored(object.ImportedExport)) {
      throw std::runtime_error(
          "Subcapture: the semaphore " + std::to_string(key) +
          " imports the payload that the command " + std::to_string(object.ImportedExport) +
          " exported, and the subcapture does not export it again, as the object it was "
          "exported from was destroyed before the range. Subcapture a range that starts "
          "before that object is destroyed.");
    }
    if (object.Type == SEMAPHORE && !object.Exports.empty()) {
      throw std::runtime_error(
          "Subcapture: the semaphore " + std::to_string(key) + " exported its payload with the " +
          "command " + std::to_string(object.Exports.front()) +
          " before the range, and the subcapture of a stream shared with another API does not "
          "restore the imports of a payload OpenCL exported yet. Subcapture a range that "
          "starts before the export.");
    }
  }
}

void CheckImportedRestorable(const std::set<stream::ObjectId>& objects) {
  const auto& session = stream::SubcaptureSession::Get();
  for (const stream::ObjectId& object : objects) {
    if (const std::string* reason = session.ObjectNotRestored(object)) {
      throw std::runtime_error("Subcapture: the range makes an OpenCL object of the OpenGL " +
                               std::string(GlKindName(object.Kind)) + " " +
                               std::to_string(object.Key) +
                               ", which the subcapture does not restore: " + *reason + ".");
    }
  }
}

void PrepareRestoreState(const StateTracker& tracker) {
  auto& handles = HandleMapService::Get();
  const auto& dispatch = g_DispatchTable;
  // The API that owns the memory reads it back while OpenCL has it released.
  for (const GITSKey key : tracker.Acquired()) {
    const StateTracker::Object& object = *tracker.Find(key);
    cl_command_queue queue = handles.GetHandle<cl_command_queue>(object.AcquiredOn);
    cl_mem memory = handles.GetHandle<cl_mem>(key);
    const bool gl = object.GlObject.Api != stream::StreamHeader::Api::API_NOT_SET;
    const cl_int result =
        gl ? dispatch.clEnqueueReleaseGLObjects.load(std::memory_order_acquire)(queue, 1, &memory,
                                                                                0, nullptr, nullptr)
           : dispatch.clEnqueueReleaseExternalMemObjectsKHR.load(std::memory_order_acquire)(
                 queue, 1, &memory, 0, nullptr, nullptr);
    Check(result, gl ? "clEnqueueReleaseGLObjects" : "clEnqueueReleaseExternalMemObjectsKHR", key);
  }
  // The work before the range completes before its results are read.
  for (const GITSKey queue : tracker.Live(QUEUE)) {
    const cl_int result = dispatch.clFinish.load(std::memory_order_acquire)(
        handles.GetHandle<cl_command_queue>(queue));
    if (result != CL_SUCCESS) {
      throw std::runtime_error("Subcapture: clFinish of the queue " + std::to_string(queue) +
                               " returned " + std::to_string(result) +
                               " before the state restore.");
    }
  }
}

void RestoreState(const StateTracker& tracker,
                  uint32_t threadId,
                  const std::function<bool(GITSKey)>& restoreContents,
                  bool markers) {
  const StateTracker::RestorePlan plan = tracker.Plan();
  auto& handles = HandleMapService::Get();
  const auto& dispatch = g_DispatchTable;

  // The queue of each context the contents of its memory are restored on.
  const std::vector<GITSKey> queues = tracker.Live(QUEUE);
  auto queueOf = [&](GITSKey context) { return ContextQueue(tracker, queues, context); };

  auto& session = stream::SubcaptureSession::Get();
  if (markers) {
    session.Record(MarkerSerializer(stream::CommonCommandId::ID_INIT_START));
  }
  for (const StreamCommandPtr& command : plan.Commands) {
    session.Record(StreamBytesSerializer(*command));
  }
  Writer writer(threadId);
  // The events of commands enqueued before the range, which completed.
  for (const GITSKey key : tracker.Live(EVENT)) {
    const StateTracker::Object& event = *tracker.Find(key);
    if (event.UserEvent) {
      continue;
    }
    if (IsLive(tracker, event.Queue)) {
      clEnqueueMarkerWithWaitListCommand marker;
      marker.m_command_queue.Key = event.Queue;
      marker.m_event.Key = {key};
      marker.m_event.HasValue = true;
      writer.Write(marker);
      continue;
    }
    clCreateUserEventCommand created;
    created.m_context.Key = event.Context;
    created.m_Return.Key = key;
    writer.Write(created);
    clSetUserEventStatusCommand status;
    status.m_event.Key = key;
    status.m_execution_status.Value = CL_COMPLETE;
    writer.Write(status);
  }
  for (const GITSKey key : plan.Live) {
    const StateTracker::Object& object = *tracker.Find(key);
    for (uint32_t i = 1; i < object.References; ++i) {
      writer.Reference(object.Type, key, false);
    }
  }

  std::set<GITSKey> copied;
  std::vector<GITSKey> objects = plan.Live;
  objects.insert(objects.end(), plan.Released.begin(), plan.Released.end());
  std::sort(objects.begin(), objects.end());
  auto contextQueue = [&](const StateTracker::Object& object, GITSKey key) {
    const GITSKey queue = queueOf(object.Context);
    if (queue == 0) {
      throw std::runtime_error(
          "Subcapture: the contents of the memory object " + std::to_string(key) +
          " cannot be restored, as its context " + std::to_string(object.Context) +
          " has no command queue when the range starts. Subcapture a range that starts where "
          "the context has one.");
    }
    return queue;
  };
  for (const GITSKey key : objects) {
    const StateTracker::Object& object = *tracker.Find(key);
    // A sub-buffer, or an image of a buffer or of another image, is restored with the object
    // whose memory it shares. A pipe is empty when the range starts, or the range does not use
    // it (CheckUses).
    if (object.Type != MEM || object.Parent != 0 || object.IsShared() || !restoreContents(key)) {
      continue;
    }
    cl_mem memory = handles.GetHandle<cl_mem>(key);
    const auto type = MemInfo<cl_mem_object_type>(memory, CL_MEM_TYPE, key);
    if (type == CL_MEM_OBJECT_BUFFER) {
      const auto size = MemInfo<size_t>(memory, CL_MEM_SIZE, key);
      if (size == 0) {
        continue;
      }
      const GITSKey queue = contextQueue(object, key);
      BufferContentsCommand contents;
      contents.m_Queue.Key = queue;
      contents.m_Buffer.Key = key;
      contents.m_Data.HasValue = true;
      contents.m_Data.Data =
          ReadBack(memory, handles.GetHandle<cl_command_queue>(queue), size, key);
      // A buffer is aligned at least as an address is.
      ToStreamAddresses(contents.m_Data.Data, nullptr);
      writer.Write(contents);
      copied.insert(queue);
      continue;
    }
    const std::optional<ImageRegion> whole = WholeImage(memory, type, key);
    if (!whole || whole->Size == 0) {
      continue;
    }
    const GITSKey queue = contextQueue(object, key);
    const GITSKey staging = WriteStaging(
        writer, object.Context,
        ReadBackImage(memory, handles.GetHandle<cl_command_queue>(queue), *whole, key));
    clEnqueueCopyBufferToImageCommand copy;
    copy.m_command_queue.Key = queue;
    copy.m_src_buffer.Key = staging;
    copy.m_dst_image.Key = key;
    copy.m_dst_origin.Data = {0, 0, 0};
    copy.m_dst_origin.HasValue = true;
    copy.m_region.Data.assign(std::begin(whole->Region), std::end(whole->Region));
    copy.m_region.HasValue = true;
    writer.Write(copy);
    writer.Reference(MEM, staging, true);
    copied.insert(queue);
  }
  // A kernel may follow any address it gets to, so every allocation gets its contents.
  for (const auto& [address, allocation] : tracker.Allocations()) {
    if (allocation.Size == 0) {
      continue;
    }
    const GITSKey queue = queueOf(allocation.Context);
    std::vector<uint8_t> data =
        ReadBackAllocation(address, allocation, handles.GetHandle<cl_command_queue>(queue));
    if (allocation.AllocatedBy->Id == CommandId::ID_CLSVMALLOC) {
      WriteAllocation<clEnqueueSVMMemcpyCommand>(writer, address, queue, std::move(data));
    } else {
      WriteAllocation<clEnqueueMemcpyINTELCommand>(writer, address, queue, std::move(data));
    }
    copied.insert(queue);
  }
  // A semaphore is created unsignaled.
  for (const GITSKey key : SignaledSemaphores(tracker)) {
    clEnqueueSignalSemaphoresKHRCommand signal;
    signal.m_command_queue.Key = SignalQueue(tracker, key);
    signal.m_num_sema_objects.Value = 1;
    signal.m_sema_objects.Key = {key};
    signal.m_sema_objects.HasValue = true;
    writer.Write(signal);
    copied.insert(signal.m_command_queue.Key);
  }
  for (const GITSKey key : tracker.Acquired()) {
    const StateTracker::Object& object = *tracker.Find(key);
    cl_command_queue queue = handles.GetHandle<cl_command_queue>(object.AcquiredOn);
    cl_mem memory = handles.GetHandle<cl_mem>(key);
    if (object.GlObject.Api != stream::StreamHeader::Api::API_NOT_SET) {
      Check(dispatch.clEnqueueAcquireGLObjects.load(std::memory_order_acquire)(queue, 1, &memory, 0,
                                                                               nullptr, nullptr),
            "clEnqueueAcquireGLObjects", key);
      WriteAcquire<clEnqueueAcquireGLObjectsCommand>(writer, object.AcquiredOn, key);
    } else {
      Check(dispatch.clEnqueueAcquireExternalMemObjectsKHR.load(std::memory_order_acquire)(
                queue, 1, &memory, 0, nullptr, nullptr),
            "clEnqueueAcquireExternalMemObjectsKHR", key);
      WriteAcquire<clEnqueueAcquireExternalMemObjectsKHRCommand>(writer, object.AcquiredOn, key);
    }
    copied.insert(object.AcquiredOn);
  }
  for (const GITSKey queue : copied) {
    writer.Finish(queue);
  }

  // The regions the application mapped, after their contents, on the queue they were mapped on
  // if it is still held.
  for (const GITSKey key : tracker.Mapped()) {
    const StateTracker::Object& object = *tracker.Find(key);
    for (const StateTracker::MappedRegion& region : object.Maps) {
      const GITSKey mappedOn =
          region.Map->GetId() == CommandId::ID_CLENQUEUEMAPBUFFER
              ? static_cast<const clEnqueueMapBufferCommand&>(*region.Map).m_command_queue.Key
              : static_cast<const clEnqueueMapImageCommand&>(*region.Map).m_command_queue.Key;
      const GITSKey onQueue = IsLive(tracker, mappedOn) ? mappedOn : contextQueue(object, key);
      if (region.Map->GetId() == CommandId::ID_CLENQUEUEMAPBUFFER) {
        WriteMap<clEnqueueMapBufferCommand>(writer, region, onQueue);
      } else {
        WriteMap<clEnqueueMapImageCommand>(writer, region, onQueue);
      }
    }
  }
  for (const auto& [address, allocation] : tracker.Allocations()) {
    for (const StateTracker::MappedRegion& region : allocation.Maps) {
      const GITSKey mappedOn =
          static_cast<const clEnqueueSVMMapCommand&>(*region.Map).m_command_queue.Key;
      WriteMap<clEnqueueSVMMapCommand>(
          writer, region, IsLive(tracker, mappedOn) ? mappedOn : queueOf(allocation.Context));
    }
  }

  for (auto key = plan.Released.rbegin(); key != plan.Released.rend(); ++key) {
    writer.Reference(tracker.Find(*key)->Type, *key, true);
  }
  if (markers) {
    session.Record(MarkerSerializer(stream::CommonCommandId::ID_INIT_END));
  }
}

void EndRange(const StateTracker& tracker,
              uint32_t threadId,
              const std::vector<std::pair<uint32_t, uint64_t>>& pendingCalls) {
  Writer writer(threadId);
  for (const auto& [thread, key] : pendingCalls) {
    BlockingCallReturnedCommand returned(thread, key);
    writer.WriteOnItsThread(returned);
  }
  // The application sets the status of these after the range; without one, the commands that
  // wait for them never complete and the queues never finish.
  for (const GITSKey key : tracker.PendingUserEvents()) {
    LOG_INFO << "OpenCL subcapture: the user event " << key << " that the command "
             << tracker.Find(key)->WaitedBy
             << " waits for gets CL_COMPLETE at the end of the range, as the application sets "
                "its status only after the range.";
    clSetUserEventStatusCommand status;
    status.m_event.Key = key;
    status.m_execution_status.Value = CL_COMPLETE;
    writer.Write(status);
  }
  for (const GITSKey queue : tracker.Live(QUEUE)) {
    writer.Finish(queue);
  }
}

} // namespace gits::opencl
