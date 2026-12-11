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
#include "handleMapService.h"
#include "handleTypeIndexAuto.h"
#include "log.h"
#include "subcaptureSession.h"

#include <algorithm>
#include <cstring>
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
    BlockingCallReturnedCommand returned(m_ThreadId, finish.m_Key);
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
  default:
    throw std::runtime_error("Subcapture: the references of the OpenCL object " +
                             std::to_string(key) + " cannot be restored.");
  }
}

void Check(cl_int result, const char* call, GITSKey key) {
  if (result != CL_SUCCESS) {
    throw std::runtime_error(
        std::string("Subcapture: ") + call + " returned " + std::to_string(result) +
        " while the state restore read back the memory object " + std::to_string(key) + ".");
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

} // namespace

void CheckRestorable(const StateTracker& tracker) {
  if (const std::vector<GITSKey> pending = tracker.PendingUserEvents(); !pending.empty()) {
    throw std::runtime_error(
        "Subcapture: the range starts while commands enqueued before it wait for the user "
        "event " +
        std::to_string(pending.front()) +
        ", whose status the application had not set, so the queues cannot finish for the "
        "state restore. Subcapture a range that starts after the application set it.");
  }
  if (tracker.SvmAllocations() != 0) {
    throw std::runtime_error(
        "Subcapture: the range starts while " + std::to_string(tracker.SvmAllocations()) +
        " allocations of shared virtual memory or unified shared memory exist, whose state "
        "restore is not supported yet. Subcapture a range from the first launch, or one that "
        "starts after the application freed them.");
  }
  if (const std::vector<GITSKey> mapped = tracker.Mapped(); !mapped.empty()) {
    throw std::runtime_error(
        "Subcapture: the range starts while regions of the memory object " +
        std::to_string(mapped.front()) +
        " are mapped, whose state restore is not supported yet. Subcapture a range from the "
        "first launch, or one that starts after the application unmapped them.");
  }
  if (const std::vector<GITSKey> semaphores = tracker.Live(SEMAPHORE); !semaphores.empty()) {
    throw std::runtime_error(
        "Subcapture: the range starts while the semaphore " + std::to_string(semaphores.front()) +
        " exists, whose state restore is not supported yet. Subcapture a range from the first "
        "launch.");
  }
  for (const GITSKey key : tracker.Live(EVENT)) {
    const StateTracker::Object& event = *tracker.Find(key);
    if (!event.UserEvent && !IsLive(tracker, event.Queue) && event.Context == 0) {
      throw std::runtime_error("Subcapture: the context of the event " + std::to_string(key) +
                               " is not known, so the state restore cannot create it.");
    }
  }
}

void RestoreState(const StateTracker& tracker,
                  uint32_t threadId,
                  const std::function<bool(GITSKey)>& restoreContents) {
  CheckRestorable(tracker);
  const StateTracker::RestorePlan plan = tracker.Plan();
  auto& handles = HandleMapService::Get();
  const auto& dispatch = g_DispatchTable;

  // The queue of each context the contents of its memory are restored on.
  const std::vector<GITSKey> queues = tracker.Live(QUEUE);
  auto queueOf = [&](GITSKey context) { return ContextQueue(tracker, queues, context); };

  // The work before the range completes before its results are read.
  for (const GITSKey queue : queues) {
    const cl_int result = dispatch.clFinish.load(std::memory_order_acquire)(
        handles.GetHandle<cl_command_queue>(queue));
    if (result != CL_SUCCESS) {
      throw std::runtime_error("Subcapture: clFinish of the queue " + std::to_string(queue) +
                               " returned " + std::to_string(result) +
                               " before the state restore.");
    }
  }

  auto& session = stream::SubcaptureSession::Get();
  session.Record(MarkerSerializer(stream::CommonCommandId::ID_INIT_START));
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
  for (const GITSKey key : objects) {
    const StateTracker::Object& object = *tracker.Find(key);
    // A sub-buffer is restored with its buffer.
    if (object.Type != MEM || object.Parent != 0 || !restoreContents(key)) {
      continue;
    }
    cl_mem memory = handles.GetHandle<cl_mem>(key);
    if (MemInfo<cl_mem_object_type>(memory, CL_MEM_TYPE, key) != CL_MEM_OBJECT_BUFFER) {
      continue;
    }
    const auto size = MemInfo<size_t>(memory, CL_MEM_SIZE, key);
    if (size == 0) {
      continue;
    }
    const GITSKey queue = queueOf(object.Context);
    if (queue == 0) {
      throw std::runtime_error(
          "Subcapture: the contents of the buffer " + std::to_string(key) +
          " cannot be restored, as its context " + std::to_string(object.Context) +
          " has no command queue when the range starts. Subcapture a range that starts where "
          "the context has one.");
    }
    clCreateBufferCommand staging;
    staging.m_context.Key = object.Context;
    staging.m_flags.Value = CL_MEM_READ_ONLY | CL_MEM_COPY_HOST_PTR;
    staging.m_size.Value = size;
    staging.m_host_ptr.Data =
        ReadBack(memory, handles.GetHandle<cl_command_queue>(queue), size, key);
    staging.m_host_ptr.InHostMemory = true;
    staging.m_host_ptr.Value = reinterpret_cast<uintptr_t>(staging.m_host_ptr.Data.data());
    staging.m_Return.Key = writer.CreateObjectKey();
    writer.Write(staging);
    clEnqueueCopyBufferCommand copy;
    copy.m_command_queue.Key = queue;
    copy.m_src_buffer.Key = staging.m_Return.Key;
    copy.m_dst_buffer.Key = key;
    copy.m_size.Value = size;
    writer.Write(copy);
    writer.Reference(MEM, staging.m_Return.Key, true);
    copied.insert(queue);
  }
  for (const GITSKey queue : copied) {
    writer.Finish(queue);
  }

  for (auto key = plan.Released.rbegin(); key != plan.Released.rend(); ++key) {
    writer.Reference(tracker.Find(*key)->Type, *key, true);
  }
  session.Record(MarkerSerializer(stream::CommonCommandId::ID_INIT_END));
}

void EndRange(const StateTracker& tracker,
              uint32_t threadId,
              const std::vector<std::pair<uint32_t, uint64_t>>& pendingCalls) {
  Writer writer(threadId);
  for (const auto& [thread, key] : pendingCalls) {
    BlockingCallReturnedCommand returned(thread, key);
    writer.WriteOnItsThread(returned);
  }
  for (const GITSKey queue : tracker.Live(QUEUE)) {
    writer.Finish(queue);
  }
}

} // namespace gits::opencl
