// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandsCustom.h"
#include "dumpLayer.h"

#include <catch2/catch_test_macros.hpp>

#include <xxhash.h>

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iterator>
#include <map>
#include <memory>
#include <mutex>
#include <new>
#include <set>
#include <stdexcept>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Checks the dump layer with a driver that is a table of fakes: memory objects that hold bytes.
// It needs no OpenCL driver.

namespace gits::opencl {
namespace {

struct FakeObject {
  cl_mem_object_type Type{CL_MEM_OBJECT_BUFFER};
  cl_mem_flags Flags{CL_MEM_READ_WRITE};
  std::vector<uint8_t> Bytes;
  size_t ElementSize{4};
  size_t Width{0};
  size_t Height{0};
  cl_image_format Format{CL_RGBA, CL_UNORM_INT8};
  cl_uint References{1};
};

std::map<cl_mem, FakeObject> g_Objects;
unsigned g_BlockingReads = 0;
unsigned g_Barriers = 0;
unsigned g_Markers = 0;
unsigned g_Flushes = 0;
std::set<cl_command_queue> g_FlushedQueues;
// Whether a flush completes the reads, as the driver may before the release of an object.
bool g_FlushCompletes = false;
cl_uint g_QueueReferenceCount = 1;
cl_int g_QueueInfoResult = CL_SUCCESS;
cl_int g_MarkerResult = CL_SUCCESS;
cl_int g_BarrierResult = CL_SUCCESS;
// Reads whose wait list is the marker the layer enqueued last.
unsigned g_ReadsAfterMarker = 0;
// Events of the application, of which the layer releases only the references it took, their
// status, CL_COMPLETE if none is set, and the reads that wait for one.
std::set<cl_event> g_ApplicationEvents;
std::map<cl_event, int> g_EventReferences;
std::map<cl_event, cl_int> g_ApplicationStatus;
unsigned g_ReadsAfterLaunch = 0;
// The status the markers start with, which is that of the launch before them, and the last one.
cl_int g_LaunchStatus = CL_COMPLETE;
cl_event g_LastMarker = nullptr;
// When not zero, the number of queries of an event after which the reads complete.
unsigned g_QueriesUntilComplete = 0;
// The reads and barriers in the order they were enqueued, and what the last barrier waits for.
std::string g_Enqueued;
std::vector<cl_event> g_BarrierWaitList;
cl_command_queue_properties g_QueueProperties = 0;
// The status the events of new reads start with, and the status of each event not released.
cl_int g_NewReadStatus = CL_COMPLETE;
std::map<cl_event, cl_int> g_Events;
std::vector<std::unique_ptr<char>> g_EventHandles;
// A host synchronizes with a command by waiting for its event, not by querying its status. When
// set, what a read of a buffer reads is in the host memory only after such a wait.
bool g_DataArrivesOnWait = false;
std::map<cl_event, std::function<void()>> g_DataNotArrived;
// What else arrives in the host memory when an event is waited for.
std::function<void()> g_ArrivesOnWait;
cl_int g_WaitResult = CL_SUCCESS;
unsigned g_Waits = 0;
// The driver can be called by an unmap on another thread. Check the waits on the test thread.
std::vector<cl_int> g_WaitStatuses;
// Waits for a command that had not completed, which block.
unsigned g_BlockingWaits = 0;
// Whether the commands are made in a callback of the application.
bool g_InApplicationCallback = false;
// Where the last read of a buffer reads to, and whether the memory a check follows was freed.
void* g_LastDestination = nullptr;
const void* g_Followed = nullptr;
bool g_FollowedFreed = false;

void NewRead(cl_bool blocking, cl_uint waitCount, const cl_event* waitList, cl_event* event) {
  if (blocking) {
    ++g_BlockingReads;
  }
  if (waitCount == 1 && g_Events.count(waitList[0]) == 1) {
    ++g_ReadsAfterMarker;
  }
  if (waitCount == 1 && g_ApplicationEvents.count(waitList[0]) == 1) {
    ++g_ReadsAfterLaunch;
  }
  if (event) {
    g_Enqueued += "R";
    g_EventHandles.push_back(std::make_unique<char>());
    *event = reinterpret_cast<cl_event>(g_EventHandles.back().get());
    g_Events[*event] = g_NewReadStatus;
  }
}

void CompleteReads(cl_int status) {
  for (auto& [event, eventStatus] : g_Events) {
    eventStatus = status;
  }
}

template <typename T>
cl_int Answer(T value, size_t size, void* out, size_t* sizeRet) {
  if (sizeRet) {
    *sizeRet = sizeof(T);
  }
  if (out) {
    if (size < sizeof(T)) {
      return CL_INVALID_VALUE;
    }
    std::memcpy(out, &value, sizeof(T));
  }
  return CL_SUCCESS;
}

void CompleteReads(cl_int status = CL_COMPLETE);

cl_int CL_API_CALL FakeFlush(cl_command_queue queue) {
  ++g_Flushes;
  g_FlushedQueues.insert(queue);
  if (g_FlushCompletes) {
    CompleteReads();
  }
  return CL_SUCCESS;
}

cl_int CL_API_CALL
FakeGetMemObjectInfo(cl_mem object, cl_mem_info name, size_t size, void* value, size_t* sizeRet) {
  const auto found = g_Objects.find(object);
  if (found == g_Objects.end()) {
    return CL_INVALID_MEM_OBJECT;
  }
  switch (name) {
  case CL_MEM_TYPE:
    return Answer(found->second.Type, size, value, sizeRet);
  case CL_MEM_FLAGS:
    return Answer(found->second.Flags, size, value, sizeRet);
  case CL_MEM_SIZE:
    return Answer(found->second.Bytes.size(), size, value, sizeRet);
  case CL_MEM_REFERENCE_COUNT:
    return Answer(found->second.References, size, value, sizeRet);
  default:
    return CL_INVALID_VALUE;
  }
}

cl_int CL_API_CALL FakeRetainMemObject(cl_mem object) {
  const auto found = g_Objects.find(object);
  if (found == g_Objects.end()) {
    return CL_INVALID_MEM_OBJECT;
  }
  ++found->second.References;
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeReleaseMemObject(cl_mem object) {
  const auto found = g_Objects.find(object);
  if (found == g_Objects.end() || found->second.References == 0) {
    return CL_INVALID_MEM_OBJECT;
  }
  --found->second.References;
  return CL_SUCCESS;
}

cl_int CL_API_CALL
FakeGetImageInfo(cl_mem object, cl_image_info name, size_t size, void* value, size_t* sizeRet) {
  const auto found = g_Objects.find(object);
  if (found == g_Objects.end()) {
    return CL_INVALID_MEM_OBJECT;
  }
  switch (name) {
  case CL_IMAGE_ELEMENT_SIZE:
    return Answer(found->second.ElementSize, size, value, sizeRet);
  case CL_IMAGE_WIDTH:
    return Answer(found->second.Width, size, value, sizeRet);
  case CL_IMAGE_HEIGHT:
    return Answer(found->second.Height, size, value, sizeRet);
  case CL_IMAGE_DEPTH:
  case CL_IMAGE_ARRAY_SIZE:
    return Answer(size_t{0}, size, value, sizeRet);
  case CL_IMAGE_FORMAT:
    return Answer(found->second.Format, size, value, sizeRet);
  default:
    return CL_INVALID_VALUE;
  }
}

// An allocation of device USM, and the context the kernels belong to.
uint8_t g_Usm[8];
const cl_context FAKE_CONTEXT = reinterpret_cast<cl_context>(&g_Usm[0]);

cl_int CL_API_CALL FakeGetMemAllocInfo(cl_context context,
                                       const void* ptr,
                                       cl_mem_info_intel name,
                                       size_t size,
                                       void* value,
                                       size_t* sizeRet) {
  if (context != FAKE_CONTEXT) {
    return CL_INVALID_CONTEXT;
  }
  const bool inside = ptr >= g_Usm && ptr < g_Usm + sizeof(g_Usm);
  switch (name) {
  case CL_MEM_ALLOC_TYPE_INTEL:
    return Answer<cl_unified_shared_memory_type_intel>(
        inside ? CL_MEM_TYPE_DEVICE_INTEL : CL_MEM_TYPE_UNKNOWN_INTEL, size, value, sizeRet);
  case CL_MEM_ALLOC_BASE_PTR_INTEL:
    return Answer<void*>(inside ? g_Usm : nullptr, size, value, sizeRet);
  case CL_MEM_ALLOC_SIZE_INTEL:
    return Answer<size_t>(inside ? sizeof(g_Usm) : 0, size, value, sizeRet);
  default:
    return CL_INVALID_VALUE;
  }
}

cl_int CL_API_CALL FakeMemcpy(cl_command_queue,
                              cl_bool blocking,
                              void* destination,
                              const void* source,
                              size_t size,
                              cl_uint waitCount,
                              const cl_event* waitList,
                              cl_event* event) {
  std::memcpy(destination, source, size);
  NewRead(blocking, waitCount, waitList, event);
  return CL_SUCCESS;
}

// Allocations of fine-grained and of coarse-grained shared virtual memory, and the copies out of
// shared virtual memory.
uint8_t g_FineSvm[16];
uint8_t g_CoarseSvm[8];
int g_SvmCopies = 0;

cl_int CL_API_CALL FakeSvmMemcpy(cl_command_queue queue,
                                 cl_bool blocking,
                                 void* destination,
                                 const void* source,
                                 size_t size,
                                 cl_uint waitCount,
                                 const cl_event* waitList,
                                 cl_event* event) {
  ++g_SvmCopies;
  return FakeMemcpy(queue, blocking, destination, source, size, waitCount, waitList, event);
}

// The address of the replay that the player maps back, and the address of the stream it gets.
constexpr uint64_t REPLAYED_ADDRESS = 0x1111;
constexpr uint64_t STREAM_ADDRESS = 0x2222;
// An address of the replay that may be either of two addresses of the stream.
constexpr uint64_t AMBIGUOUS_ADDRESS = 0x3333;

// The positions of the data whose addresses the player mapped back, in their memory.
std::vector<uintptr_t> g_StreamAddressSources;

size_t FakeStreamAddresses(uint8_t* data, size_t size, const void* source, size_t* ambiguous) {
  g_StreamAddressSources.push_back(reinterpret_cast<uintptr_t>(source));
  size_t changed = 0;
  for (size_t offset = 0; offset + sizeof(uint64_t) <= size; offset += sizeof(uint64_t)) {
    uint64_t word{};
    std::memcpy(&word, data + offset, sizeof(word));
    if (word == AMBIGUOUS_ADDRESS) {
      ++*ambiguous;
    }
    if (word == REPLAYED_ADDRESS) {
      std::memcpy(data + offset, &STREAM_ADDRESS, sizeof(word));
      ++changed;
    }
  }
  return changed;
}

cl_int CL_API_CALL
FakeGetKernelInfo(cl_kernel, cl_kernel_info name, size_t size, void* value, size_t* sizeRet) {
  if (name == CL_KERNEL_CONTEXT) {
    return Answer(FAKE_CONTEXT, size, value, sizeRet);
  }
  if (name != CL_KERNEL_FUNCTION_NAME) {
    return CL_INVALID_VALUE;
  }
  static const char KERNEL_NAME[] = "add";
  if (sizeRet) {
    *sizeRet = sizeof(KERNEL_NAME);
  }
  if (value) {
    if (size < sizeof(KERNEL_NAME)) {
      return CL_INVALID_VALUE;
    }
    std::memcpy(value, KERNEL_NAME, sizeof(KERNEL_NAME));
  }
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeReadBuffer(cl_command_queue,
                                  cl_mem buffer,
                                  cl_bool blocking,
                                  size_t offset,
                                  size_t size,
                                  void* ptr,
                                  cl_uint waitCount,
                                  const cl_event* waitList,
                                  cl_event* event) {
  const auto found = g_Objects.find(buffer);
  if (found == g_Objects.end() || offset + size > found->second.Bytes.size()) {
    return CL_INVALID_VALUE;
  }
  NewRead(blocking, waitCount, waitList, event);
  g_LastDestination = ptr;
  const uint8_t* from = found->second.Bytes.data() + offset;
  if (g_DataArrivesOnWait && !blocking && event != nullptr) {
    g_DataNotArrived[*event] = [ptr, bytes = std::vector<uint8_t>(from, from + size)] {
      std::memcpy(ptr, bytes.data(), bytes.size());
    };
  } else {
    std::memcpy(ptr, from, size);
  }
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeReadBufferRect(cl_command_queue,
                                      cl_mem buffer,
                                      cl_bool blocking,
                                      const size_t* bufferOrigin,
                                      const size_t* hostOrigin,
                                      const size_t* region,
                                      size_t bufferRowPitch,
                                      size_t bufferSlicePitch,
                                      size_t hostRowPitch,
                                      size_t hostSlicePitch,
                                      void* ptr,
                                      cl_uint waitCount,
                                      const cl_event* waitList,
                                      cl_event* event) {
  const auto found = g_Objects.find(buffer);
  if (found == g_Objects.end()) {
    return CL_INVALID_VALUE;
  }
  const auto pitches = [&](size_t& rowPitch, size_t& slicePitch) {
    rowPitch = rowPitch != 0 ? rowPitch : region[0];
    slicePitch = slicePitch != 0 ? slicePitch : rowPitch * region[1];
  };
  pitches(bufferRowPitch, bufferSlicePitch);
  pitches(hostRowPitch, hostSlicePitch);
  for (size_t z = 0; z < region[2]; ++z) {
    for (size_t y = 0; y < region[1]; ++y) {
      const size_t from = (bufferOrigin[2] + z) * bufferSlicePitch +
                          (bufferOrigin[1] + y) * bufferRowPitch + bufferOrigin[0];
      const size_t to =
          (hostOrigin[2] + z) * hostSlicePitch + (hostOrigin[1] + y) * hostRowPitch + hostOrigin[0];
      if (from + region[0] > found->second.Bytes.size()) {
        return CL_INVALID_VALUE;
      }
      std::memcpy(static_cast<uint8_t*>(ptr) + to, found->second.Bytes.data() + from, region[0]);
    }
  }
  NewRead(blocking, waitCount, waitList, event);
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeReadImage(cl_command_queue,
                                 cl_mem image,
                                 cl_bool blocking,
                                 const size_t*,
                                 const size_t* region,
                                 size_t,
                                 size_t,
                                 void* ptr,
                                 cl_uint waitCount,
                                 const cl_event* waitList,
                                 cl_event* event) {
  const auto found = g_Objects.find(image);
  if (found == g_Objects.end() ||
      region[0] * region[1] * found->second.ElementSize > found->second.Bytes.size()) {
    return CL_INVALID_VALUE;
  }
  const size_t size = region[0] * region[1] * found->second.ElementSize;
  std::memcpy(ptr, found->second.Bytes.data(), size);
  NewRead(blocking, waitCount, waitList, event);
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeGetCommandQueueInfo(
    cl_command_queue, cl_command_queue_info name, size_t size, void* value, size_t* sizeRet) {
  if (g_QueueInfoResult != CL_SUCCESS) {
    return g_QueueInfoResult;
  }
  if (name == CL_QUEUE_REFERENCE_COUNT) {
    return Answer(g_QueueReferenceCount, size, value, sizeRet);
  }
  if (name != CL_QUEUE_PROPERTIES) {
    return CL_INVALID_VALUE;
  }
  return Answer(g_QueueProperties, size, value, sizeRet);
}

cl_int CL_API_CALL FakeMarker(cl_command_queue, cl_uint, const cl_event*, cl_event* event) {
  if (g_MarkerResult != CL_SUCCESS) {
    return g_MarkerResult;
  }
  ++g_Markers;
  const cl_int status = g_NewReadStatus;
  g_NewReadStatus = g_LaunchStatus;
  NewRead(CL_FALSE, 0, nullptr, event);
  g_Enqueued.back() = 'M';
  g_NewReadStatus = status;
  g_LastMarker = *event;
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeBarrier(cl_command_queue,
                               cl_uint waitCount,
                               const cl_event* waitList,
                               cl_event*) {
  if (g_BarrierResult != CL_SUCCESS) {
    return g_BarrierResult;
  }
  ++g_Barriers;
  g_Enqueued += "B";
  g_BarrierWaitList.assign(waitList, waitList + waitCount);
  return CL_SUCCESS;
}

// A layer that a command of the application reaches while the driver queries an event, as a
// callback of the application may.
DumpLayer* g_ReenteredLayer = nullptr;
void OtherCommand(DumpLayer& dumpLayer);
// What the application does while the driver queries an event.
std::function<void()> g_DuringQuery;

cl_int CL_API_CALL
FakeGetEventInfo(cl_event event, cl_event_info name, size_t size, void* value, size_t* sizeRet) {
  if (DumpLayer* layer = std::exchange(g_ReenteredLayer, nullptr)) {
    OtherCommand(*layer);
  }
  if (const std::function<void()> during = std::exchange(g_DuringQuery, nullptr)) {
    during();
  }
  if (g_QueriesUntilComplete != 0 && --g_QueriesUntilComplete == 0) {
    CompleteReads();
  }
  if (name != CL_EVENT_COMMAND_EXECUTION_STATUS) {
    return CL_INVALID_VALUE;
  }
  if (g_ApplicationEvents.count(event) == 1) {
    const auto status = g_ApplicationStatus.find(event);
    return Answer(status != g_ApplicationStatus.end() ? status->second : CL_COMPLETE, size, value,
                  sizeRet);
  }
  const auto found = g_Events.find(event);
  if (found == g_Events.end()) {
    return CL_INVALID_EVENT;
  }
  return Answer(found->second, size, value, sizeRet);
}

cl_int CL_API_CALL FakeWaitForEvents(cl_uint count, const cl_event* events) {
  // As the recorder, which does not call the driver in a callback of the application.
  if (g_InApplicationCallback) {
    return CL_SUCCESS;
  }
  ++g_Waits;
  for (cl_uint i = 0; i < count; ++i) {
    cl_int status = CL_QUEUED;
    if (FakeGetEventInfo(events[i], CL_EVENT_COMMAND_EXECUTION_STATUS, sizeof(status), &status,
                         nullptr) != CL_SUCCESS) {
      return CL_INVALID_EVENT;
    }
    if (status > CL_COMPLETE) {
      ++g_BlockingWaits;
    }
    g_WaitStatuses.push_back(status);
  }
  if (g_WaitResult != CL_SUCCESS) {
    return g_WaitResult;
  }
  for (cl_uint i = 0; i < count; ++i) {
    const auto found = g_DataNotArrived.find(events[i]);
    if (found != g_DataNotArrived.end()) {
      found->second();
      g_DataNotArrived.erase(found);
    }
  }
  if (g_ArrivesOnWait) {
    g_ArrivesOnWait();
  }
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeRetainEvent(cl_event event) {
  if (g_ApplicationEvents.count(event) == 1) {
    ++g_EventReferences[event];
    return CL_SUCCESS;
  }
  return CL_INVALID_EVENT;
}

cl_int CL_API_CALL FakeReleaseEvent(cl_event event) {
  if (g_ApplicationEvents.count(event) == 1) {
    return --g_EventReferences[event] >= 0 ? CL_SUCCESS : CL_INVALID_EVENT;
  }
  return g_Events.erase(event) == 1 ? CL_SUCCESS : CL_INVALID_EVENT;
}

// Whether the layer released every reference it took to an event of the application.
bool ApplicationEventsReleased() {
  return std::all_of(g_EventReferences.begin(), g_EventReferences.end(),
                     [](const auto& references) { return references.second == 0; });
}

PluginDriverFunctions FakeDriver(bool isPlayer) {
  PluginDriverFunctions driver;
  driver.clGetMemObjectInfo = &FakeGetMemObjectInfo;
  driver.clRetainMemObject = &FakeRetainMemObject;
  driver.clReleaseMemObject = &FakeReleaseMemObject;
  driver.clGetImageInfo = &FakeGetImageInfo;
  driver.clGetKernelInfo = &FakeGetKernelInfo;
  driver.clEnqueueReadBuffer = &FakeReadBuffer;
  driver.clEnqueueReadImage = &FakeReadImage;
  driver.clEnqueueReadBufferRect = &FakeReadBufferRect;
  driver.clGetCommandQueueInfo = &FakeGetCommandQueueInfo;
  driver.clEnqueueMarkerWithWaitList = &FakeMarker;
  driver.clEnqueueBarrierWithWaitList = &FakeBarrier;
  driver.clGetEventInfo = &FakeGetEventInfo;
  driver.clWaitForEvents = &FakeWaitForEvents;
  driver.InApplicationCallback = [] { return g_InApplicationCallback; };
  driver.clRetainEvent = &FakeRetainEvent;
  driver.clReleaseEvent = &FakeReleaseEvent;
  driver.clFlush = &FakeFlush;
  driver.clGetMemAllocInfoINTEL = &FakeGetMemAllocInfo;
  driver.clEnqueueMemcpyINTEL = &FakeMemcpy;
  driver.clEnqueueSVMMemcpy = &FakeSvmMemcpy;
  if (isPlayer) {
    driver.StreamAddresses = &FakeStreamAddresses;
  }
  return driver;
}

// Fake handles: addresses that are different from each other.
char g_Handles[24];
cl_mem Mem(size_t index) {
  return reinterpret_cast<cl_mem>(&g_Handles[index]);
}
cl_kernel Kernel(size_t index) {
  return reinterpret_cast<cl_kernel>(&g_Handles[8 + index]);
}
cl_command_queue Queue(size_t index = 0) {
  return reinterpret_cast<cl_command_queue>(&g_Handles[14 + index]);
}
cl_event ApplicationEvent(size_t index) {
  const auto event = reinterpret_cast<cl_event>(&g_Handles[16 + index]);
  g_ApplicationEvents.insert(event);
  return event;
}

std::string Hex(const std::vector<uint8_t>& bytes) {
  char text[19];
  std::snprintf(text, sizeof(text), "0x%016llx",
                static_cast<unsigned long long>(XXH3_64bits(bytes.data(), bytes.size())));
  return text;
}

std::vector<std::string> Lines(const std::string& path) {
  std::vector<std::string> lines;
  std::ifstream file(path);
  for (std::string line; std::getline(file, line);) {
    lines.push_back(line);
  }
  return lines;
}

bool Has(const std::string& line, const std::string& part) {
  return line.find(part) != std::string::npos;
}

// A set of memory objects and a layer that writes to a file of its own.
struct Fixture {
  explicit Fixture(const char* name, DumpConfig config = {}, bool isPlayer = false) {
    g_Objects.clear();
    g_BlockingReads = 0;
    g_Barriers = 0;
    g_Markers = 0;
    g_Flushes = 0;
    g_FlushedQueues.clear();
    g_FlushCompletes = false;
    g_QueueReferenceCount = 1;
    g_QueueInfoResult = CL_SUCCESS;
    g_DuringQuery = nullptr;
    g_MarkerResult = CL_SUCCESS;
    g_BarrierResult = CL_SUCCESS;
    g_ReadsAfterMarker = 0;
    g_ApplicationEvents.clear();
    g_EventReferences.clear();
    g_ApplicationStatus.clear();
    g_ReadsAfterLaunch = 0;
    g_LaunchStatus = CL_COMPLETE;
    g_LastMarker = nullptr;
    g_QueriesUntilComplete = 0;
    g_Enqueued.clear();
    g_BarrierWaitList.clear();
    g_QueueProperties = 0;
    g_NewReadStatus = CL_COMPLETE;
    g_Events.clear();
    g_DataArrivesOnWait = false;
    g_DataNotArrived.clear();
    g_ArrivesOnWait = nullptr;
    g_WaitResult = CL_SUCCESS;
    g_Waits = 0;
    g_BlockingWaits = 0;
    g_InApplicationCallback = false;
    g_LastDestination = nullptr;
    g_Followed = nullptr;
    g_FollowedFreed = false;
    g_SvmCopies = 0;
    path =
        (std::filesystem::temp_directory_path() / (std::string("gits_dump_test_") + name)).string();
    config.Output = path;
    if (config.Kernels.empty()) {
      config.Kernels = "-";
    }
    layer = std::make_unique<DumpLayer>(config, FakeDriver(isPlayer), isPlayer);
  }

  void SetObject(cl_kernel kernel, cl_uint index, cl_mem object, GITSKey key) {
    const cl_mem handle = object;
    clSetKernelArgCommand command(1, kernel, index, sizeof(handle), &handle);
    command.m_arg_value.ContentType = KernelArgValueArgument::Content::MemObject;
    command.m_arg_value.Key = key;
    command.m_Return.Value = CL_SUCCESS;
    layer->Post(command);
  }

  void SetValue(cl_kernel kernel, cl_uint index) {
    const cl_uint value = 7;
    clSetKernelArgCommand command(1, kernel, index, sizeof(value), &value);
    command.m_Return.Value = CL_SUCCESS;
    layer->Post(command);
  }

  void Launch(cl_kernel kernel, uint64_t key, cl_int result = CL_SUCCESS) {
    LaunchOn(0, kernel, key, nullptr, nullptr, result);
  }

  // A launch on queue queue that returns event to the application, if any, and waits for
  // waitFor, if any.
  void LaunchOn(size_t queue,
                cl_kernel kernel,
                uint64_t key,
                cl_event event,
                cl_event waitFor,
                cl_int result = CL_SUCCESS) {
    const size_t size = 1;
    clEnqueueNDRangeKernelCommand command(1, Queue(queue), kernel, 1, nullptr, &size, nullptr,
                                          waitFor != nullptr ? 1 : 0,
                                          waitFor != nullptr ? &waitFor : nullptr);
    command.m_command_queue.Key = 1000 + queue;
    command.m_Key = key;
    command.m_Return.Value = result;
    if (event != nullptr) {
      command.m_event.Capture(&event, 1);
    }
    layer->Post(command);
  }

  std::string path;
  std::unique_ptr<DumpLayer> layer;
};

// The recorder follows the callbacks of the application only for a layer that waits for commands.
void TestWaitsForCommands() {
  const auto waits = [](const std::string& kernels, bool reads) {
    DumpConfig config;
    config.Kernels = kernels;
    config.Reads = reads;
    // These change how the layer dumps, and alone dump nothing.
    config.OmitReadOnly = true;
    config.RawData = true;
    config.Images = true;
    const Fixture fixture("waits.yml", config);
    return fixture.layer->WaitsForCommands();
  };
  UNSCOPED_INFO("a layer that dumps no launch and no read does not wait for commands");
  CHECK(!waits("-", false));
  UNSCOPED_INFO("one that dumps launches does");
  CHECK((waits("+", false) && waits("2", false)));
  UNSCOPED_INFO("and so does one that dumps reads");
  CHECK(waits("-", true));
}

void TestKernelSelection() {
  DumpConfig config;
  config.Kernels = "2";
  Fixture fixture("select.yml", config);
  g_Objects[Mem(0)].Bytes = {1, 2, 3, 4};
  g_Objects[Mem(1)].Bytes = {9, 9};
  g_Objects[Mem(1)].Flags = CL_MEM_READ_ONLY;
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.SetObject(Kernel(0), 1, Mem(1), 11);
  fixture.SetValue(Kernel(0), 2);
  fixture.Launch(Kernel(0), 100);
  UNSCOPED_INFO("a launch that is not selected writes nothing");
  CHECK(Lines(fixture.path).empty());
  fixture.Launch(Kernel(0), 200);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("the selected launch writes an entry for each object argument");
  CHECK(lines.size() == 2);
  UNSCOPED_INFO("the layer does not block in its reads");
  CHECK(g_BlockingReads == 0);
  if (lines.size() == 2) {
    UNSCOPED_INFO("the entry names the launch, the kernel and the object");
    CHECK((Has(lines[0], "Kind: Kernel, Key: 200, Launch: 2, Kernel: \"add\", Arg: 0, "
                         "Object: O10, Type: Buffer, Size: 4") &&
           Has(lines[1], "Arg: 1, Object: O11, Type: Buffer, Size: 2")));
    UNSCOPED_INFO("the entry holds the hash of the bytes");
    CHECK((Has(lines[0], "Hash: " + Hex({1, 2, 3, 4})) && Has(lines[1], "Hash: " + Hex({9, 9}))));
  }
  fixture.Launch(Kernel(0), 300);
  UNSCOPED_INFO("a launch after the selected one writes nothing more");
  CHECK(Lines(fixture.path).size() == 2);
}

void TestLaunchNumbers() {
  DumpConfig config;
  config.Kernels = "2-3";
  Fixture fixture("numbers.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.Launch(Kernel(0), 100);
  fixture.Launch(Kernel(0), 200, CL_OUT_OF_RESOURCES);
  UNSCOPED_INFO("a selected launch that failed writes nothing");
  CHECK(Lines(fixture.path).empty());
  clEnqueueTaskCommand task(1, Queue(), Kernel(0), 0, nullptr);
  task.m_Key = 250;
  task.m_Return.Value = CL_SUCCESS;
  Layer& layer = *fixture.layer;
  layer.Post(task);
  UNSCOPED_INFO("clEnqueueTask writes nothing");
  CHECK(Lines(fixture.path).empty());
  fixture.Launch(Kernel(0), 300);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("a failed launch is numbered and clEnqueueTask is not");
  CHECK((lines.size() == 1 && Has(lines[0], "Key: 300, Launch: 3,")));
}

// A plugin closes the recorder before the application exits; the stream holds the commands up
// to the close.
void TestRecorderClose() {
  DumpConfig config;
  config.Kernels = "+";
  config.Reads = true;
  Fixture fixture("close.yml", config, false);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.Launch(Kernel(0), 100);
  fixture.layer->StopDumping();
  fixture.Launch(Kernel(0), 200);
  const std::vector<uint8_t> bytes = {5, 6, 7, 8};
  clEnqueueReadBufferCommand read(1, Queue(), Mem(0), CL_TRUE, 0, 4,
                                  const_cast<uint8_t*>(bytes.data()), 0, nullptr);
  read.m_ptr.InHostMemory = true;
  read.m_Key = 300;
  read.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(read);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("the launches and reads after the close of the recorder are not dumped");
  CHECK((lines.size() == 1 && Has(lines[0], "Key: 100, Launch: 1,")));
}

// A command of the application that is not a launch, after which the layer checks its reads.
void OtherCommand(DumpLayer& dumpLayer) {
  clFlushCommand command(1, Queue());
  command.m_Return.Value = CL_SUCCESS;
  Layer& layer = dumpLayer;
  layer.Post(command);
}

void TestLaunchWaitingForApplication() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("waiting.yml", config);
  g_Objects[Mem(0)].Bytes = {1, 2};
  g_Objects[Mem(1)].Bytes = {3};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.SetObject(Kernel(0), 1, Mem(1), 11);
  // The kernel waits for a user event that the application completes later, so the reads after
  // it do not complete before.
  g_NewReadStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 100);
  UNSCOPED_INFO("a launch that waits does not block the application");
  CHECK((g_BlockingReads == 0 && g_Events.size() == 3));
  UNSCOPED_INFO("the reads wait for a marker after the launch, which the layer keeps");
  CHECK((g_Markers == 1 && g_ReadsAfterMarker == 2 && g_Events.count(g_LastMarker) == 1));
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("nothing is written before the reads complete");
  CHECK(Lines(fixture.path).empty());
  CompleteReads();
  OtherCommand(*fixture.layer);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("the entries are written once the reads completed");
  CHECK((lines.size() == 2 && Has(lines[0], "Key: 100, Launch: 1,") &&
         Has(lines[0], "Hash: " + Hex({1, 2})) && Has(lines[1], "Hash: " + Hex({3}))));
  UNSCOPED_INFO("the events of the reads and the marker are released");
  CHECK(g_Events.empty());
  UNSCOPED_INFO("nothing is left at the exit");
  CHECK(fixture.layer->Drain(std::chrono::milliseconds(0)) == 0);
}

void TestReadsThatDoNotComplete() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("incomplete.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  g_NewReadStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 100);
  // The read is enqueued after the marker.
  const cl_event first = reinterpret_cast<cl_event>(g_EventHandles.back().get());
  g_NewReadStatus = CL_COMPLETE;
  fixture.Launch(Kernel(0), 200);
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("a later launch of the queue waits for an earlier one");
  CHECK(Lines(fixture.path).empty());
  g_Events[first] = CL_OUT_OF_RESOURCES;
  OtherCommand(*fixture.layer);
  auto lines = Lines(fixture.path);
  UNSCOPED_INFO("a read that failed is an entry with the error");
  CHECK((lines.size() == 2 && Has(lines[0], "Key: 100,") &&
         Has(lines[0], "Error: " + std::to_string(CL_OUT_OF_RESOURCES)) &&
         Has(lines[1], "Key: 200,") && Has(lines[1], "Hash: ")));

  g_NewReadStatus = CL_RUNNING;
  fixture.Launch(Kernel(0), 300);
  UNSCOPED_INFO("a launch whose reads did not complete is counted at the exit");
  CHECK(fixture.layer->Drain(std::chrono::milliseconds(20)) == 1);
  lines = Lines(fixture.path);
  UNSCOPED_INFO("and its entry says it is not dumped");
  CHECK((lines.size() == 3 && Has(lines[2], "Key: 300,") &&
         Has(lines[2], "Object: O10, Skipped: NotCompleteAtExit}")));
}

void TestReadsWaitedFor() {
  DumpConfig config;
  config.Kernels = "+";
  config.Reads = true;
  const std::vector<uint8_t> bytes = {1, 2, 3, 4};
  {
    Fixture fixture("waited_for.yml", config);
    g_Objects[Mem(0)].Bytes = bytes;
    fixture.SetObject(Kernel(0), 0, Mem(0), 10);
    g_DataArrivesOnWait = true;
    g_NewReadStatus = CL_QUEUED;
    fixture.Launch(Kernel(0), 100);
    OtherCommand(*fixture.layer);
    UNSCOPED_INFO("a read that did not complete is not waited for");
    CHECK((g_Waits == 0 && Lines(fixture.path).empty()));
    CompleteReads();
    OtherCommand(*fixture.layer);
    auto lines = Lines(fixture.path);
    UNSCOPED_INFO("a read that completed is waited for before its bytes are hashed");
    CHECK((lines.size() == 1 && Has(lines[0], "Hash: " + Hex(bytes)) && g_BlockingWaits == 0));

    g_NewReadStatus = CL_QUEUED;
    fixture.Launch(Kernel(0), 200);
    g_Followed = g_LastDestination;
    CompleteReads();
    UNSCOPED_INFO("so is one that completed by the exit");
    CHECK(fixture.layer->Drain(std::chrono::milliseconds(0)) == 0);
    lines = Lines(fixture.path);
    UNSCOPED_INFO("and its bytes are hashed");
    CHECK((lines.size() == 2 && Has(lines[1], "Hash: " + Hex(bytes)) && g_BlockingWaits == 0));
    UNSCOPED_INFO("after which the layer frees them");
    CHECK(g_FollowedFreed);
    g_Followed = nullptr;
  }
  {
    Fixture fixture("wait_fails.yml", config);
    g_Objects[Mem(0)].Bytes = bytes;
    fixture.SetObject(Kernel(0), 0, Mem(0), 10);
    g_DataArrivesOnWait = true;
    g_WaitResult = CL_OUT_OF_HOST_MEMORY;
    g_NewReadStatus = CL_QUEUED;
    fixture.Launch(Kernel(0), 100);
    g_Followed = g_LastDestination;
    CompleteReads();
    OtherCommand(*fixture.layer);
    const auto lines = Lines(fixture.path);
    UNSCOPED_INFO("a read that cannot be waited for is an entry with the error and no hash");
    CHECK((lines.size() == 1 && Has(lines[0], "Error: " + std::to_string(CL_OUT_OF_HOST_MEMORY)) &&
           !Has(lines[0], "Hash: ") && g_Events.empty()));
    UNSCOPED_INFO("and the bytes it may still write are left to it");
    CHECK(!g_FollowedFreed);
    g_Followed = nullptr;
  }
  {
    DumpConfig limited = config;
    limited.MaxPendingBytes = bytes.size();
    Fixture fixture("wait_fails_limit.yml", limited);
    g_Objects[Mem(0)].Bytes = bytes;
    fixture.SetObject(Kernel(0), 0, Mem(0), 10);
    g_WaitResult = CL_OUT_OF_HOST_MEMORY;
    fixture.Launch(Kernel(0), 100);
    OtherCommand(*fixture.layer);
    g_WaitResult = CL_SUCCESS;
    fixture.Launch(Kernel(0), 200);
    OtherCommand(*fixture.layer);
    const auto lines = Lines(fixture.path);
    UNSCOPED_INFO("bytes left to a read count against the limit");
    CHECK((lines.size() == 2 && Has(lines[1], "Skipped: MemoryLimit")));
  }
  {
    Fixture fixture("map_waited_for.yml", config);
    std::vector<uint8_t> mapped(bytes.size());
    g_ArrivesOnWait = [&] { std::copy(bytes.begin(), bytes.end(), mapped.begin()); };
    clEnqueueMapBufferCommand map(1, Queue(), Mem(0), CL_FALSE, CL_MAP_READ, 0, mapped.size(), 0,
                                  nullptr);
    map.m_Key = 50;
    map.m_buffer.Key = 12;
    map.m_Return.Value = reinterpret_cast<uintptr_t>(mapped.data());
    fixture.layer->Post(map);
    OtherCommand(*fixture.layer);
    auto lines = Lines(fixture.path);
    UNSCOPED_INFO("a map that completed is waited for before its region is hashed");
    CHECK((lines.size() == 1 && Has(lines[0], "Hash: " + Hex(bytes)) && g_BlockingWaits == 0));

    g_WaitResult = CL_OUT_OF_HOST_MEMORY;
    map.m_Key = 51;
    fixture.layer->Post(map);
    OtherCommand(*fixture.layer);
    lines = Lines(fixture.path);
    UNSCOPED_INFO("a map that cannot be waited for is an entry with the error and no hash");
    CHECK((lines.size() == 2 && Has(lines[1], "Error: " + std::to_string(CL_OUT_OF_HOST_MEMORY)) &&
           !Has(lines[1], "Hash: ") && g_Events.empty()));
  }
}

void TestOutOfOrderQueue() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("out_of_order.yml", config);
  g_QueueProperties = CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE;
  g_Objects[Mem(0)].Bytes = {1};
  g_Objects[Mem(1)].Bytes = {2};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.SetObject(Kernel(0), 1, Mem(1), 11);

  fixture.LaunchOn(0, Kernel(0), 100, nullptr, nullptr);
  fixture.LaunchOn(0, Kernel(0), 200, ApplicationEvent(0), ApplicationEvent(1));
  auto lines = Lines(fixture.path);
  UNSCOPED_INFO("a launch without an event or with a wait list is skipped, enqueueing nothing");
  CHECK((g_Markers == 0 && g_Barriers == 0 && g_Enqueued.empty() && lines.size() == 4 &&
         Has(lines[0], "Key: 100, Launch: 1,") &&
         Has(lines[0], "Object: O10, Skipped: OutOfOrderNoEvent}") &&
         Has(lines[3], "Key: 200, Launch: 2,") &&
         Has(lines[3], "Object: O11, Skipped: OutOfOrderWaitList}")));

  g_NewReadStatus = CL_QUEUED;
  fixture.LaunchOn(0, Kernel(0), 300, ApplicationEvent(2), nullptr);
  UNSCOPED_INFO("the reads wait for the event of the launch, with no marker");
  CHECK((g_Markers == 0 && g_ReadsAfterLaunch == 2));
  std::vector<cl_event> reads;
  for (const auto& [event, status] : g_Events) {
    reads.push_back(event);
  }
  std::vector<cl_event> barrierWaitList = g_BarrierWaitList;
  std::sort(barrierWaitList.begin(), barrierWaitList.end());
  UNSCOPED_INFO("a barrier after the reads waits for them only");
  CHECK((g_Enqueued == "RRB" && barrierWaitList == reads));
  CompleteReads();
  OtherCommand(*fixture.layer);
  lines = Lines(fixture.path);
  UNSCOPED_INFO("and the entries are written once the reads completed");
  CHECK((lines.size() == 6 && Has(lines[4], "Key: 300,") && Has(lines[4], "Hash: " + Hex({1}))));
  UNSCOPED_INFO("the layer releases only the references it took to the events of the application");
  CHECK((g_EventReferences.size() == 1 && ApplicationEventsReleased()));

  g_BarrierResult = CL_OUT_OF_RESOURCES;
  fixture.LaunchOn(0, Kernel(0), 400, ApplicationEvent(3), nullptr);
  CompleteReads();
  OtherCommand(*fixture.layer);
  lines = Lines(fixture.path);
  UNSCOPED_INFO("when the barrier fails, the entries have its error");
  CHECK((lines.size() == 8 && Has(lines[6], "Key: 400,") &&
         Has(lines[6], "Error: " + std::to_string(CL_OUT_OF_RESOURCES)) && !Has(lines[7], "Hash")));
  UNSCOPED_INFO("the reads after it completed");
  CHECK(g_Events.empty());
}

void TestInOrderQueueWithEvent() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("in_order_event.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.LaunchOn(0, Kernel(0), 100, ApplicationEvent(0), ApplicationEvent(1));
  UNSCOPED_INFO("on an in-order queue the reads wait for the event of the launch");
  CHECK((g_Markers == 0 && g_Barriers == 0 && g_ReadsAfterLaunch == 1 &&
         Lines(fixture.path).size() == 1));
}

void TestMarkerThatFails() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("marker.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  g_MarkerResult = CL_OUT_OF_HOST_MEMORY;
  fixture.Launch(Kernel(0), 100);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("when the marker fails, nothing is read and the entries have its error");
  CHECK((g_Enqueued.empty() && lines.size() == 1 &&
         Has(lines[0],
             "Object: O10, Type: Buffer, Error: " + std::to_string(CL_OUT_OF_HOST_MEMORY) + "}")));
  UNSCOPED_INFO("and nothing is pending");
  CHECK(fixture.layer->Drain(std::chrono::milliseconds(0)) == 0);
}

void TestNothingToRead() {
  DumpConfig config;
  config.Kernels = "+";
  config.OmitReadOnly = true;
  Fixture fixture("nothing.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  g_Objects[Mem(0)].Flags = CL_MEM_READ_ONLY;
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.SetObject(Kernel(1), 0, Mem(1), 11);
  g_QueueProperties = CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE;
  fixture.LaunchOn(0, Kernel(0), 100, ApplicationEvent(0), nullptr);
  UNSCOPED_INFO("a launch with no object to read enqueues nothing and writes nothing");
  CHECK((g_Enqueued.empty() && Lines(fixture.path).empty()));
  fixture.LaunchOn(0, Kernel(1), 200, ApplicationEvent(1), nullptr);
  UNSCOPED_INFO("a launch whose reads all failed enqueues no barrier and is written at once");
  CHECK((g_Barriers == 0 && Lines(fixture.path).size() == 1));
  UNSCOPED_INFO("and nothing is pending");
  CHECK(fixture.layer->Drain(std::chrono::milliseconds(0)) == 0);
}

void TestQueuesAreIndependent() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("queues.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  g_NewReadStatus = CL_QUEUED;
  fixture.LaunchOn(0, Kernel(0), 100, nullptr, nullptr);
  g_NewReadStatus = CL_COMPLETE;
  fixture.LaunchOn(1, Kernel(0), 200, nullptr, nullptr);
  OtherCommand(*fixture.layer);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("a queue whose reads did not complete does not hold back another");
  CHECK((lines.size() == 1 && Has(lines[0], "Key: 200,")));
  UNSCOPED_INFO("the launch left is counted at the exit");
  CHECK(fixture.layer->Drain(std::chrono::milliseconds(0)) == 1);
  UNSCOPED_INFO("after flushing only its queue");
  CHECK(g_FlushedQueues == std::set<cl_command_queue>{Queue(0)});
}

void TestExit() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("exit.yml", config);
  g_LaunchStatus = CL_QUEUED;
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  g_NewReadStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 100);
  g_NewReadStatus = CL_COMPLETE;
  fixture.Launch(Kernel(0), 200);
  fixture.Launch(Kernel(0), 300);
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("the later launches of a queue wait for its oldest");
  CHECK(Lines(fixture.path).empty());
  UNSCOPED_INFO("the exit counts the launch whose reads did not complete");
  CHECK(fixture.layer->Drain(std::chrono::milliseconds(20)) == 1);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("and writes those after it whose reads completed, and that it is not dumped");
  CHECK((lines.size() == 3 && Has(lines[0], "Key: 200,") && Has(lines[1], "Key: 300,") &&
         Has(lines[2], "Key: 100,") && Has(lines[2], "Skipped: NotCompleteAtExit}")));
  UNSCOPED_INFO("after flushing the queue once");
  CHECK(g_Flushes == 1);
}

void TestMemoryLimit() {
  DumpConfig config;
  config.Kernels = "+";
  config.MaxPendingBytes = 4;
  Fixture fixture("memory.yml", config);
  g_Objects[Mem(0)].Bytes = {1, 2, 3, 4, 5, 6};
  g_Objects[Mem(1)].Bytes = {7};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.SetObject(Kernel(1), 0, Mem(1), 11);
  g_NewReadStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 100);
  UNSCOPED_INFO("an object larger than the limit is read when nothing is pending");
  CHECK(g_Enqueued == "MR");
  fixture.Launch(Kernel(1), 200);
  UNSCOPED_INFO("an object that does not fit while reads are pending is not read, with no marker");
  CHECK(g_Enqueued == "MR");
  CompleteReads();
  OtherCommand(*fixture.layer);
  g_NewReadStatus = CL_COMPLETE;
  fixture.Launch(Kernel(1), 300);
  auto lines = Lines(fixture.path);
  UNSCOPED_INFO("its entry says why, and the objects are read again once the reads completed");
  CHECK((lines.size() == 3 && Has(lines[0], "Key: 200,") &&
         Has(lines[0], "Object: O11, Skipped: MemoryLimit}") && Has(lines[1], "Key: 100,") &&
         Has(lines[1], "Size: 6") && Has(lines[2], "Key: 300,") &&
         Has(lines[2], "Hash: " + Hex({7}))));
}

// An object whose bytes cannot be allocated is not read, and leaves the memory for pending reads
// to the others.
void TestObjectThatCannotBeAllocated() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("allocation.yml", config);
  FakeObject& image = g_Objects[Mem(0)];
  image.Type = CL_MEM_OBJECT_IMAGE2D;
  image.Width = size_t{1} << 58;
  image.Height = 1;
  g_Objects[Mem(1)].Bytes = {1, 2};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.SetObject(Kernel(0), 1, Mem(1), 11);
  fixture.Launch(Kernel(0), 100);
  fixture.Launch(Kernel(0), 200);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("an object that cannot be allocated is skipped, and the others are read after it");
  CHECK((lines.size() == 4 && Has(lines[0], "Object: O10, Skipped: OutOfHostMemory}") &&
         Has(lines[1], "Object: O11, Type: Buffer, Size: 2") && Has(lines[3], "Key: 200,") &&
         Has(lines[3], "Object: O11, Type: Buffer, Size: 2")));
}

// The application may wait only for its own events, which flushes no queue the reads are left in.
void TestReadsFlushedOnceLaunchEnded() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("flushed.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  g_NewReadStatus = CL_QUEUED;
  g_LaunchStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 100);
  g_Flushes = 0;
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("the queue of reads after a launch that runs is not flushed");
  CHECK(g_Flushes == 0);
  g_Events[g_LastMarker] = CL_COMPLETE;
  OtherCommand(*fixture.layer);
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("the queue of reads after a launch that ended is flushed once");
  CHECK((g_Flushes == 1 && g_FlushedQueues.count(Queue()) == 1 && Lines(fixture.path).empty()));
  CompleteReads();
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("the entries are written once the reads completed");
  CHECK(Lines(fixture.path).size() == 1);
}

void TestCommandDuringQuery() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("reentry.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  g_NewReadStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 100);
  CompleteReads();
  g_ReenteredLayer = fixture.layer.get();
  OtherCommand(*fixture.layer);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO(
      "a command that the driver calls back for while the layer checks the reads returns, and "
      "the entries are written once");
  CHECK((g_ReenteredLayer == nullptr && lines.size() == 1));
}

void TestMapsAndUnmapsDuringQueries() {
  // Run assertions on the test thread. A deadlock leaves the driver using the fixture, so the
  // watchdog must end the process rather than unwind the test.
  std::jthread watchdog([](std::stop_token stop) {
    std::mutex mutex;
    std::unique_lock lock(mutex);
    std::condition_variable_any condition;
    condition.wait_for(lock, stop, std::chrono::seconds(60), [] { return false; });
    if (!stop.stop_requested()) {
      std::fputs("Timed out waiting for maps and unmaps during queries and waits\n", stderr);
      std::fflush(stderr);
      std::_Exit(1);
    }
  });

  DumpConfig config;
  config.Kernels = "+";
  config.Reads = true;
  std::vector<uint8_t> first, second, third;
  Fixture fixture("map_reentry.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  const auto map = [&](uint64_t key, std::vector<uint8_t>& region, GITSKey buffer = 10) {
    region = {static_cast<uint8_t>(key)};
    clEnqueueMapBufferCommand command(1, Queue(), Mem(0), CL_FALSE, CL_MAP_READ, 0, region.size(),
                                      0, nullptr);
    command.m_Key = key;
    command.m_buffer.Key = buffer;
    command.m_Return.Value = reinterpret_cast<uintptr_t>(region.data());
    fixture.layer->Post(command);
  };
  // What the region holds once the driver unmapped it is not its contents.
  const auto unmap = [&](std::vector<uint8_t>& region) {
    clEnqueueUnmapMemObjectCommand command(1, Queue(), Mem(0), region.data(), 0, nullptr);
    command.m_memobj.Key = 10;
    fixture.layer->Pre(command);
    region[0] = 0;
  };
  // Whether the entry of `key` is the only one of it, with the contents of its region.
  const auto recorded = [&](uint64_t key) {
    const std::string part = "Key: " + std::to_string(key) + ",";
    size_t found = 0;
    bool hashed = false;
    for (const std::string& line : Lines(fixture.path)) {
      if (Has(line, part)) {
        ++found;
        hashed = Has(line, "Hash: " + Hex({static_cast<uint8_t>(key)}));
      }
    }
    return found == 1 && hashed;
  };
  const auto inCallback = [](const std::function<void()>& callback) {
    g_DuringQuery = [callback] {
      g_InApplicationCallback = true;
      callback();
      g_InApplicationCallback = false;
    };
  };

  g_LaunchStatus = CL_QUEUED;
  map(100, first);
  CompleteReads();
  g_LaunchStatus = CL_COMPLETE;
  inCallback([&] { map(101, second); });
  OtherCommand(*fixture.layer);
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("a map made in a callback that the driver runs while the layer checks the maps is "
                "recorded");
  CHECK((recorded(100) && recorded(101)));

  g_LaunchStatus = CL_QUEUED;
  map(102, first);
  map(103, second);
  CompleteReads();
  inCallback([&] {
    unmap(first);
    unmap(second);
  });
  OtherCommand(*fixture.layer);
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO(
      "a region unmapped in a callback that the driver runs while the layer checks the maps is "
      "read before the unmap");
  CHECK((recorded(102) && recorded(103)));

  g_NewReadStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 200);
  g_NewReadStatus = CL_COMPLETE;
  g_LaunchStatus = CL_COMPLETE;
  CompleteReads();
  inCallback([&] {
    map(104, third);
    unmap(third);
  });
  OtherCommand(*fixture.layer);
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("so is one unmapped in a callback while the layer checks the reads of a launch");
  CHECK(recorded(104));

  g_LaunchStatus = CL_QUEUED;
  map(109, first);
  inCallback([&] { unmap(first); });
  OtherCommand(*fixture.layer);
  CompleteReads();
  g_LaunchStatus = CL_COMPLETE;
  OtherCommand(*fixture.layer);
  std::vector<std::string> unmapped;
  for (const std::string& line : Lines(fixture.path)) {
    if (Has(line, "Key: 109,")) {
      unmapped.push_back(line);
    }
  }
  UNSCOPED_INFO(
      "a region unmapped in a callback before its map completed is skipped, and not hashed later");
  CHECK((unmapped.size() == 1 && Has(unmapped[0], "Skipped: NotCompleteAtUnmap}") &&
         !Has(unmapped[0], "Hash")));

  // A map of shared virtual memory and one of a buffer in that memory return the same address.
  const auto mapShared = [&](uint64_t key, std::vector<uint8_t>& region) {
    clEnqueueSVMMapCommand command(1, Queue(), CL_FALSE, CL_MAP_READ, region.data(), region.size(),
                                   0, nullptr);
    command.m_Key = key;
    command.m_Return.Value = CL_SUCCESS;
    fixture.layer->Post(command);
  };
  const auto entryHas = [&](uint64_t key, const std::string& part) {
    for (const std::string& line : Lines(fixture.path)) {
      if (Has(line, "Key: " + std::to_string(key) + ",")) {
        return Has(line, part);
      }
    }
    return false;
  };
  g_LaunchStatus = CL_QUEUED;
  map(110, first);
  mapShared(111, first);
  map(112, second);
  mapShared(113, second);
  // Two buffers over the same memory map to the same address too.
  map(114, third);
  map(115, third, 11);
  inCallback([&] {
    unmap(first);
    unmap(third);
  });
  OtherCommand(*fixture.layer);
  clEnqueueSVMUnmapCommand unmapShared(1, Queue(), second.data(), 0, nullptr);
  fixture.layer->Pre(unmapShared);
  CompleteReads();
  g_LaunchStatus = CL_COMPLETE;
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("an unmap of a buffer skips no map of shared virtual memory at the same address");
  CHECK((entryHas(110, "Skipped: NotCompleteAtUnmap}") && entryHas(111, "Hash: ")));
  UNSCOPED_INFO("nor does an unmap of shared virtual memory skip the map of a buffer");
  CHECK((entryHas(113, "Skipped: NotCompleteAtUnmap}") && entryHas(112, "Hash: ")));
  UNSCOPED_INFO("nor does an unmap of one buffer skip the map of another at the same address");
  CHECK((entryHas(114, "Skipped: NotCompleteAtUnmap}") && entryHas(115, "Hash: ")));

  // While the layer waits for a map, the region is unmapped in a callback that the driver runs on
  // that thread, or by another thread. The event stays until the wait returned.
  for (const bool otherThread : {false, true}) {
    const uint64_t key = otherThread ? 108 : 105;
    g_LaunchStatus = CL_QUEUED;
    map(key, first);
    const cl_event mapped = g_LastMarker;
    CompleteReads();
    g_LaunchStatus = CL_COMPLETE;
    bool unmapInWait = true;
    bool eventKept = false;
    g_ArrivesOnWait = [&] {
      if (!std::exchange(unmapInWait, false)) {
        return;
      }
      if (otherThread) {
        std::thread([&] { unmap(first); }).join();
      } else {
        g_InApplicationCallback = true;
        unmap(first);
        g_InApplicationCallback = false;
      }
      eventKept = g_Events.count(mapped) == 1;
    };
    OtherCommand(*fixture.layer);
    g_ArrivesOnWait = nullptr;
    UNSCOPED_INFO((otherThread
                       ? "and one that another thread unmaps while the layer waits for its map"
                       : "and one unmapped in a callback while the layer waits for its map"));
    CHECK((!unmapInWait && recorded(key)));
    UNSCOPED_INFO("whose event the unmap leaves to the wait");
    CHECK(eventKept);
  }
  UNSCOPED_INFO("the events of the maps are released");
  CHECK(g_Events.empty());

  g_LaunchStatus = CL_QUEUED;
  map(106, first);
  clEnqueueUnmapMemObjectCommand unmapNull(1, Queue(), Mem(0), nullptr, 0, nullptr);
  fixture.layer->Pre(unmapNull);
  clEnqueueSVMUnmapCommand svmUnmapNull(1, Queue(), nullptr, 0, nullptr);
  fixture.layer->Pre(svmUnmapNull);
  CompleteReads();
  g_LaunchStatus = CL_COMPLETE;
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("an unmap of a null pointer, which the driver rejects, skips no map");
  CHECK(recorded(106));

  g_LaunchStatus = CL_QUEUED;
  map(107, first);
  fixture.layer.reset();
  UNSCOPED_INFO("the layer does not call the driver for a map left at its destruction");
  CHECK(!g_Events.empty());
}
void TestQueueRelease() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("queue_release.yml", config);
  g_LaunchStatus = CL_QUEUED;
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  g_NewReadStatus = CL_QUEUED;
  fixture.LaunchOn(0, Kernel(0), 100, nullptr, nullptr);
  fixture.LaunchOn(1, Kernel(0), 200, nullptr, nullptr);
  const auto release = [&](size_t queue) {
    clReleaseCommandQueueCommand command(1, Queue(queue));
    command.m_command_queue.Key = 1000 + queue;
    fixture.layer->Pre(command);
  };
  g_QueueReferenceCount = 2;
  release(0);
  g_QueueReferenceCount = 1;
  release(1);
  UNSCOPED_INFO("both launches are counted at the exit");
  CHECK(fixture.layer->Drain(std::chrono::milliseconds(0)) == 2);
  UNSCOPED_INFO("only the queue the application kept a reference to is flushed");
  CHECK(g_FlushedQueues == std::set<cl_command_queue>{Queue(0)});
}

// The release of the last reference of the application to an object; what the layer stopped the
// recorder with, if it did.
std::string ReleaseObject(Fixture& fixture, size_t object, GITSKey key) {
  clReleaseMemObjectCommand command(1, Mem(object));
  command.m_memobj.Key = key;
  try {
    fixture.layer->Pre(command);
  } catch (const std::runtime_error& error) {
    return error.what();
  }
  return {};
}

std::string SetCallback(Fixture& fixture, cl_event event) {
  clSetEventCallbackCommand command(1, event, CL_COMPLETE, nullptr, nullptr);
  command.m_Return.Value = CL_SUCCESS;
  Layer& layer = *fixture.layer;
  try {
    layer.Post(command);
  } catch (const std::runtime_error& error) {
    return error.what();
  }
  return {};
}

void TestEntriesLeftByCallbacks() {
  DumpConfig config;
  config.Kernels = "+";
  config.Reads = true;
  Fixture fixture("callbacks.yml", config);
  UNSCOPED_INFO("the recorder follows the callbacks of the application for the plugin");
  CHECK(fixture.layer->WaitsForCommands());
  g_Objects[Mem(0)].Bytes = {1, 2};
  g_Objects[Mem(1)].Bytes = {3};
  g_Objects[Mem(1)].Flags = CL_MEM_READ_WRITE | CL_MEM_USE_HOST_PTR;
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.SetObject(Kernel(1), 0, Mem(1), 11);
  g_NewReadStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 100);
  g_NewReadStatus = CL_COMPLETE;
  CompleteReads();
  g_InApplicationCallback = true;
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("a callback of the application, which cannot wait, leaves the entries");
  CHECK((Lines(fixture.path).empty() && g_Waits == 0));
  g_InApplicationCallback = false;
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("which a later command writes");
  CHECK((Lines(fixture.path).size() == 1 && g_Waits == 1));

  std::vector<uint8_t> first = {4}, second = {5};
  const auto map = [&](uint64_t key, std::vector<uint8_t>& region) {
    clEnqueueMapBufferCommand command(1, Queue(), Mem(0), CL_FALSE, CL_MAP_READ, 0, region.size(),
                                      0, nullptr);
    command.m_Key = key;
    command.m_buffer.Key = 10;
    command.m_Return.Value = reinterpret_cast<uintptr_t>(region.data());
    fixture.layer->Post(command);
  };
  g_LaunchStatus = CL_QUEUED;
  map(200, first);
  map(201, second);
  CompleteReads();
  g_InApplicationCallback = true;
  clEnqueueUnmapMemObjectCommand unmap(1, Queue(), Mem(0), first.data(), 0, nullptr);
  unmap.m_memobj.Key = 10;
  fixture.layer->Pre(unmap);
  auto lines = Lines(fixture.path);
  UNSCOPED_INFO("an unmap in a callback records its region alone");
  CHECK((lines.size() == 2 && Has(lines[1], "Key: 200,") && Has(lines[1], "Hash: " + Hex(first))));
  g_InApplicationCallback = false;
  OtherCommand(*fixture.layer);
  lines = Lines(fixture.path);
  UNSCOPED_INFO("and a later command the others");
  CHECK((lines.size() == 3 && Has(lines[2], "Key: 201,")));

  g_NewReadStatus = CL_QUEUED;
  fixture.Launch(Kernel(1), 300);
  ReleaseObject(fixture, 1, 11);
  CompleteReads();
  g_InApplicationCallback = true;
  clGetEventInfoCommand query(1, g_LastMarker, CL_EVENT_COMMAND_EXECUTION_STATUS, sizeof(cl_int));
  query.m_Return.Value = CL_SUCCESS;
  Layer& layer = *fixture.layer;
  layer.Post(query);
  UNSCOPED_INFO(
      "but a callback that learns of the end of commands writes those of released objects");
  CHECK(Lines(fixture.path).size() == 4);
}

void TestHostMemoryRelease() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("host_memory.yml", config);
  g_LaunchStatus = CL_QUEUED;
  Layer& layer = *fixture.layer;
  g_Objects[Mem(0)].Bytes = {1};
  g_Objects[Mem(0)].Flags = CL_MEM_READ_WRITE | CL_MEM_USE_HOST_PTR;
  g_Objects[Mem(1)].Bytes = {2};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.SetObject(Kernel(1), 0, Mem(1), 11);
  g_NewReadStatus = CL_QUEUED;
  fixture.Launch(Kernel(1), 100);
  ReleaseObject(fixture, 1, 11);
  UNSCOPED_INFO("the release of an object without host memory neither flushes nor waits");
  CHECK((g_Flushes == 0 && Lines(fixture.path).empty()));
  CompleteReads();
  OtherCommand(*fixture.layer);

  fixture.Launch(Kernel(0), 200);
  g_Events[g_LastMarker] = CL_COMPLETE;
  g_QueriesUntilComplete = 3;
  ReleaseObject(fixture, 0, 10);
  auto lines = Lines(fixture.path);
  UNSCOPED_INFO(
      "the last release after the launch ended flushes and waits until the reads completed");
  CHECK((g_Flushes == 1 && lines.size() == 2 && Has(lines[1], "Key: 200,") &&
         Has(lines[1], "Hash: " + Hex({1}))));
  UNSCOPED_INFO("and the layer released the object then");
  CHECK(g_Objects[Mem(0)].References == 1);

  fixture.Launch(Kernel(0), 300);
  g_Objects[Mem(0)].References = 2;
  ReleaseObject(fixture, 0, 10);
  UNSCOPED_INFO("the release of a reference that is not the last neither flushes nor waits");
  CHECK((g_Flushes == 1 && Lines(fixture.path).size() == 2));
  g_Objects[Mem(0)].References = 1;
  CompleteReads();
  OtherCommand(*fixture.layer);

  // The launch waits for a user event that the application completes after the release.
  g_LaunchStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 400);
  cl_event launchEnd = g_LastMarker;
  ReleaseObject(fixture, 0, 10);
  UNSCOPED_INFO(
      "the last release before the launch ended returns at once, and the layer holds the object");
  CHECK((g_Flushes == 1 && Lines(fixture.path).size() == 3 && g_Objects[Mem(0)].References == 2));
  g_Events[launchEnd] = CL_COMPLETE;
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO(
      "a command after which the application does not know that commands ended does not wait");
  CHECK(Lines(fixture.path).size() == 3);
  g_QueriesUntilComplete = 2;
  clFinishCommand finish(1, Queue());
  finish.m_Return.Value = CL_SUCCESS;
  layer.Post(finish);
  lines = Lines(fixture.path);
  UNSCOPED_INFO("after clFinish the layer waits for the reads, and the entry has the contents");
  CHECK((lines.size() == 4 && Has(lines[3], "Key: 400,") && Has(lines[3], "Hash: " + Hex({1})) &&
         g_Objects[Mem(0)].References == 1));

  fixture.Launch(Kernel(0), 500);
  launchEnd = g_LastMarker;
  ReleaseObject(fixture, 0, 10);
  g_Events[launchEnd] = CL_COMPLETE;
  const uint8_t byte = 0;
  clEnqueueWriteBufferCommand write(1, Queue(), Mem(0), CL_FALSE, 0, 1, &byte, 0, nullptr);
  write.m_Return.Value = CL_SUCCESS;
  layer.Post(write);
  UNSCOPED_INFO("a write that does not block does not wait");
  CHECK(Lines(fixture.path).size() == 4);
  write.m_blocking_write.Value = CL_TRUE;
  g_QueriesUntilComplete = 2;
  layer.Post(write);
  UNSCOPED_INFO("a blocking write waits");
  CHECK(Lines(fixture.path).size() == 5);
  fixture.Launch(Kernel(0), 600);
  launchEnd = g_LastMarker;
  ReleaseObject(fixture, 0, 10);
  g_Events[launchEnd] = CL_COMPLETE;
  uint8_t readByte = 0;
  clEnqueueReadBufferCommand read(1, Queue(), Mem(0), CL_TRUE, 0, 1, &readByte, 0, nullptr);
  read.m_Return.Value = CL_SUCCESS;
  g_QueriesUntilComplete = 2;
  layer.Post(read);
  UNSCOPED_INFO("a blocking read waits");
  CHECK(Lines(fixture.path).size() == 6);
  fixture.Launch(Kernel(0), 700);
  launchEnd = g_LastMarker;
  ReleaseObject(fixture, 0, 10);
  g_Events[launchEnd] = CL_COMPLETE;
  uint8_t usm[2] = {};
  clEnqueueMemcpyINTELCommand copy(1, Queue(), CL_FALSE, &usm[0], &usm[1], 1, 0, nullptr);
  copy.m_Return.Value = CL_SUCCESS;
  layer.Post(copy);
  UNSCOPED_INFO("a copy of unified shared memory that does not block does not wait");
  CHECK(Lines(fixture.path).size() == 6);
  copy.m_blocking.Value = CL_TRUE;
  g_QueriesUntilComplete = 2;
  layer.Post(copy);
  UNSCOPED_INFO("a blocking copy of unified shared memory waits");
  CHECK(Lines(fixture.path).size() == 7);
  fixture.Launch(Kernel(0), 800);
  launchEnd = g_LastMarker;
  ReleaseObject(fixture, 0, 10);
  g_Events[launchEnd] = CL_COMPLETE;
  clMemBlockingFreeINTELCommand blockingFree(1, nullptr, &usm[0]);
  blockingFree.m_Return.Value = CL_INVALID_VALUE;
  layer.Post(blockingFree);
  UNSCOPED_INFO("a blocking free that failed does not wait");
  CHECK(Lines(fixture.path).size() == 7);
  blockingFree.m_Return.Value = CL_SUCCESS;
  g_QueriesUntilComplete = 2;
  layer.Post(blockingFree);
  UNSCOPED_INFO("a blocking free waits");
  CHECK(Lines(fixture.path).size() == 8);
  UNSCOPED_INFO("nothing is left");
  CHECK((fixture.layer->Drain(std::chrono::milliseconds(0)) == 0 && g_Events.empty() &&
         g_Objects[Mem(0)].References == 1));
}

void TestHostMemoryReleaseAndCallbacks() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("host_memory_callbacks.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  g_Objects[Mem(0)].Flags = CL_MEM_READ_WRITE | CL_MEM_USE_HOST_PTR;
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  const cl_event ran = ApplicationEvent(0);
  const cl_event gate = ApplicationEvent(1);
  g_ApplicationStatus[gate] = CL_SUBMITTED;
  SetCallback(fixture, gate);
  SetCallback(fixture, ran);
  UNSCOPED_INFO("the layer holds the events that the application sets callbacks for");
  CHECK((g_EventReferences[ran] == 1 && g_EventReferences[gate] == 1));

  g_NewReadStatus = CL_QUEUED;
  g_LaunchStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 100);
  std::string error = ReleaseObject(fixture, 0, 10);
  UNSCOPED_INFO("the release before the launch ended stops while an event callback may still run");
  CHECK((Has(error, "event callback") && Has(error, "(launch 1)")));
  UNSCOPED_INFO("and the layer released the event whose callback ran");
  CHECK((g_EventReferences[ran] == 0 && g_EventReferences[gate] == 1));
  CompleteReads();
  OtherCommand(*fixture.layer);

  g_ApplicationStatus[gate] = CL_COMPLETE;
  fixture.Launch(Kernel(0), 200);
  error = ReleaseObject(fixture, 0, 10);
  UNSCOPED_INFO("once the callbacks ran, the release does not stop");
  CHECK((error.empty() && ApplicationEventsReleased()));
  error = SetCallback(fixture, ApplicationEvent(2));
  UNSCOPED_INFO("a callback set while the reads of a released object wait for a launch stops");
  CHECK((Has(error, "sets an event callback") && Has(error, "launch 2:")));
  CompleteReads();
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("a callback set once the reads completed does not stop");
  CHECK(SetCallback(fixture, ApplicationEvent(3)).empty());

  fixture.Launch(Kernel(0), 300);
  g_DuringQuery = [&]() { error = ReleaseObject(fixture, 0, 10); };
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO(
      "a release in a callback that the driver runs while the layer checks the reads stops");
  CHECK(Has(error, "in a callback that the driver runs"));
}

void TestHostMemoryReleaseInPlayer() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("host_memory_player.yml", config, true);
  g_LaunchStatus = CL_QUEUED;
  g_Objects[Mem(0)].Bytes = {1};
  g_Objects[Mem(0)].Flags = CL_MEM_READ_WRITE | CL_MEM_USE_HOST_PTR;
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  g_NewReadStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 100);
  ReleaseObject(fixture, 0, 10);
  UNSCOPED_INFO("the player, which keeps the memory, holds the object and does not wait");
  CHECK((g_Flushes == 0 && Lines(fixture.path).empty() && g_Objects[Mem(0)].References == 2));
  CompleteReads();
  OtherCommand(*fixture.layer);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("and the entry has the contents once the reads completed");
  CHECK((lines.size() == 1 && Has(lines[0], "Hash: " + Hex({1})) &&
         g_Objects[Mem(0)].References == 1));
}

void TestQueueThatCannotBeQueried() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("queue_query.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  g_QueueInfoResult = CL_INVALID_COMMAND_QUEUE;
  fixture.Launch(Kernel(0), 100);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO(
      "a queue whose properties cannot be queried is not read, and the entries have the error");
  CHECK((g_Enqueued.empty() && lines.size() == 1 &&
         Has(lines[0], "Object: O10, Error: " + std::to_string(CL_INVALID_COMMAND_QUEUE) + "}")));
}

void TestLaunchDuringExit() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("launch_during_exit.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  g_NewReadStatus = CL_QUEUED;
  fixture.LaunchOn(0, Kernel(0), 100, nullptr, nullptr);
  g_DuringQuery = [&]() { fixture.LaunchOn(1, Kernel(0), 200, nullptr, nullptr); };
  UNSCOPED_INFO("the exit counts a launch made while it checks the reads");
  CHECK(fixture.layer->Drain(std::chrono::milliseconds(0)) == 2);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("and writes the entries only of the launches it checked");
  CHECK((lines.size() == 1 && Has(lines[0], "Key: 100,")));
}

void TestOmitReadOnly() {
  DumpConfig config;
  config.Kernels = "+";
  config.OmitReadOnly = true;
  Fixture fixture("readonly.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  g_Objects[Mem(1)].Bytes = {2};
  g_Objects[Mem(1)].Flags = CL_MEM_READ_ONLY;
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.SetObject(Kernel(0), 1, Mem(1), 11);
  fixture.Launch(Kernel(0), 5);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("an object created read only is left out");
  CHECK((lines.size() == 1 && Has(lines[0], "O10")));
}

void TestArgumentsOfKernels() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("arguments.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  g_Objects[Mem(1)].Bytes = {2};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.SetObject(Kernel(0), 1, Mem(1), 11);

  clCloneKernelCommand clone(1, Kernel(0));
  clone.m_Return.Value = Kernel(1);
  fixture.layer->Post(clone);
  fixture.Launch(Kernel(1), 7);
  UNSCOPED_INFO("a cloned kernel has the arguments of its source");
  CHECK(Lines(fixture.path).size() == 2);

  fixture.SetValue(Kernel(1), 1);
  fixture.Launch(Kernel(1), 8);
  UNSCOPED_INFO("a value takes the place of an object argument");
  CHECK(Lines(fixture.path).size() == 3);
  fixture.Launch(Kernel(0), 9);
  UNSCOPED_INFO("the source kernel keeps its arguments");
  CHECK(Lines(fixture.path).size() == 5);

  clSetKernelArgSVMPointerCommand svm(1, Kernel(0), 1, nullptr);
  svm.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(svm);
  fixture.Launch(Kernel(0), 12);
  UNSCOPED_INFO("shared virtual memory takes the place of an object argument");
  CHECK(Lines(fixture.path).size() == 6);
  fixture.SetObject(Kernel(0), 1, Mem(1), 11);
  clSetKernelArgMemPointerINTELCommand usm(1, Kernel(0), 1, nullptr);
  usm.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(usm);
  fixture.Launch(Kernel(0), 13);
  UNSCOPED_INFO("unified shared memory takes the place of an object argument");
  CHECK(Lines(fixture.path).size() == 7);
  fixture.SetObject(Kernel(0), 1, Mem(1), 11);

  clCreateKernelCommand created(1, nullptr, "add");
  created.m_Return.Value = Kernel(1);
  fixture.layer->Post(created);
  fixture.Launch(Kernel(1), 10);
  UNSCOPED_INFO("a new kernel at the address of an old one has no arguments");
  CHECK(Lines(fixture.path).size() == 7);

  g_Objects.erase(Mem(0));
  fixture.Launch(Kernel(0), 11);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("an object the driver cannot read is an entry with the error");
  CHECK((lines.size() == 9 && Has(lines[7], "Error: " + std::to_string(CL_INVALID_MEM_OBJECT)) &&
         !Has(lines[7], "Hash")));
}

void TestImageArgument() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("image.yml", config);
  FakeObject& image = g_Objects[Mem(0)];
  image.Type = CL_MEM_OBJECT_IMAGE2D;
  image.Width = 2;
  image.Height = 2;
  image.ElementSize = 4;
  image.Bytes.assign(16, 3);
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.Launch(Kernel(0), 5);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("an image is read as the pixels it has");
  CHECK((lines.size() == 1 && Has(lines[0], "Type: Image2D, Size: 16") &&
         Has(lines[0], "Hash: " + Hex(image.Bytes))));
}

void TestUsmArgument() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("usm.yml", config);
  for (size_t i = 0; i < sizeof(g_Usm); ++i) {
    g_Usm[i] = static_cast<uint8_t>(i);
  }
  clSetKernelArgMemPointerINTELCommand usm(1, Kernel(0), 0, g_Usm + 2);
  usm.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(usm);
  char stream[19];
  std::snprintf(stream, sizeof(stream), "0x%016llx",
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_Usm + 2)));
  fixture.Launch(Kernel(0), 5);
  auto lines = Lines(fixture.path);
  UNSCOPED_INFO(
      "the whole allocation is read, named by the address and the offset of the argument");
  CHECK((lines.size() == 1 &&
         Has(lines[0],
             std::string("Arg: 0, Object: ") + stream + ", Offset: 2, Type: DeviceUSM, Size: 8") &&
         Has(lines[0], "Hash: " + Hex(std::vector<uint8_t>(g_Usm, g_Usm + sizeof(g_Usm))))));
  UNSCOPED_INFO("the layer does not block in its reads of USM");
  CHECK(g_BlockingReads == 0);

  g_NewReadStatus = CL_SUBMITTED;
  fixture.Launch(Kernel(0), 6);
  UNSCOPED_INFO("a read in flight writes nothing yet");
  CHECK(Lines(fixture.path).size() == 1);
  g_QueriesUntilComplete = 1;
  clMemFreeINTELCommand other(1, FAKE_CONTEXT, &stream);
  fixture.layer->Pre(other);
  UNSCOPED_INFO("a free of other memory does not wait");
  CHECK(Lines(fixture.path).size() == 1);
  clMemFreeINTELCommand free(1, FAKE_CONTEXT, g_Usm);
  fixture.layer->Pre(free);
  lines = Lines(fixture.path);
  UNSCOPED_INFO("a free of USM waits for the reads of the allocation in flight");
  CHECK((lines.size() == 2 && Has(lines[1], "Key: 6") && Has(lines[1], "Hash")));

  g_NewReadStatus = CL_SUBMITTED;
  fixture.Launch(Kernel(0), 8);
  g_QueriesUntilComplete = 3;
  UsmMemoryUpdateCommand update(1);
  update.m_Address = reinterpret_cast<uintptr_t>(g_Usm);
  fixture.layer->Pre(update);
  lines = Lines(fixture.path);
  UNSCOPED_INFO("a write of what the host wrote waits for the reads of the allocation");
  CHECK((lines.size() == 3 && Has(lines[2], "Key: 8") && Has(lines[2], "Hash")));
  g_NewReadStatus = CL_COMPLETE;

  clSetKernelArgMemPointerINTELCommand outside(1, Kernel(0), 0, &stream);
  outside.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(outside);
  fixture.Launch(Kernel(0), 7);
  lines = Lines(fixture.path);
  UNSCOPED_INFO("an address in no allocation is an entry without contents");
  CHECK((lines.size() == 4 && Has(lines[3], "Type: Other") && !Has(lines[3], "Hash")));
}

void TestUsmExecInfo() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("usm_exec_info.yml", config);
  const cl_bool indirect = CL_TRUE;
  clSetKernelExecInfoCommand flag(1, Kernel(0), CL_KERNEL_EXEC_INFO_INDIRECT_DEVICE_ACCESS_INTEL,
                                  sizeof(indirect), &indirect);
  flag.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(flag);
  fixture.Launch(Kernel(0), 5);
  UNSCOPED_INFO("an indirect access flag alone reads nothing");
  CHECK(Lines(fixture.path).empty());

  const void* listed[] = {g_Usm + 4};
  clSetKernelExecInfoCommand pointers(1, Kernel(0), CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL,
                                      sizeof(listed), listed);
  pointers.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(pointers);
  fixture.Launch(Kernel(0), 6);
  char stream[19];
  std::snprintf(stream, sizeof(stream), "0x%016llx",
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(g_Usm + 4)));
  auto lines = Lines(fixture.path);
  UNSCOPED_INFO("an address set with CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL is read as its allocation");
  CHECK((lines.size() == 1 && Has(lines[0], std::string("Arg: ExecInfo0, Object: ") + stream +
                                                ", Offset: 4, Type: DeviceUSM, Size: 8")));

  clCloneKernelCommand clone(1, Kernel(0));
  clone.m_Return.Value = Kernel(1);
  fixture.layer->Post(clone);
  fixture.Launch(Kernel(1), 7);
  UNSCOPED_INFO("a cloned kernel has the addresses of its source");
  CHECK(Lines(fixture.path).size() == 2);

  clSetKernelExecInfoCommand none(1, Kernel(0), CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL, 0, nullptr);
  none.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(none);
  fixture.Launch(Kernel(0), 8);
  UNSCOPED_INFO("an empty list replaces the addresses");
  CHECK(Lines(fixture.path).size() == 2);
}

std::string StreamAddress(const void* address) {
  char text[19];
  std::snprintf(text, sizeof(text), "0x%016llx",
                static_cast<unsigned long long>(reinterpret_cast<uintptr_t>(address)));
  return text;
}

void TestFineGrainedSvm() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("svm_fine.yml", config);
  for (size_t i = 0; i < sizeof(g_FineSvm); ++i) {
    g_FineSvm[i] = static_cast<uint8_t>(i);
  }
  clSVMAllocCommand fine(1, FAKE_CONTEXT, CL_MEM_SVM_FINE_GRAIN_BUFFER, sizeof(g_FineSvm), 0);
  fine.m_Return.Value = reinterpret_cast<uintptr_t>(g_FineSvm);
  fixture.layer->Post(fine);
  clSVMAllocCommand coarse(1, FAKE_CONTEXT, CL_MEM_READ_WRITE, sizeof(g_CoarseSvm), 0);
  coarse.m_Return.Value = reinterpret_cast<uintptr_t>(g_CoarseSvm);
  fixture.layer->Post(coarse);

  clSetKernelArgSVMPointerCommand argument(1, Kernel(0), 0, g_FineSvm + 3);
  argument.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(argument);
  clSetKernelArgSVMPointerCommand coarseArgument(1, Kernel(0), 1, g_CoarseSvm);
  coarseArgument.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(coarseArgument);
  fixture.Launch(Kernel(0), 5);
  auto lines = Lines(fixture.path);
  UNSCOPED_INFO("an argument in fine-grained SVM is read as its whole allocation, and one in "
                "coarse-grained SVM is not read");
  CHECK((lines.size() == 1 &&
         Has(lines[0], "Arg: 0, Object: " + StreamAddress(g_FineSvm + 3) +
                           ", Offset: 3, Type: FineGrainedSVM, Size: 16") &&
         Has(lines[0],
             "Hash: " + Hex(std::vector<uint8_t>(std::begin(g_FineSvm), std::end(g_FineSvm)))) &&
         g_SvmCopies == 1 && g_BlockingReads == 0));

  const void* listed[] = {g_CoarseSvm, g_FineSvm + 8};
  clSetKernelExecInfoCommand pointers(1, Kernel(1), CL_KERNEL_EXEC_INFO_SVM_PTRS, sizeof(listed),
                                      listed);
  pointers.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(pointers);
  clCloneKernelCommand clone(1, Kernel(1));
  clone.m_Return.Value = Kernel(2);
  fixture.layer->Post(clone);
  fixture.Launch(Kernel(2), 6);
  lines = Lines(fixture.path);
  UNSCOPED_INFO(
      "an address in fine-grained SVM set with CL_KERNEL_EXEC_INFO_SVM_PTRS is read as its "
      "allocation, also for a cloned kernel");
  CHECK((lines.size() == 2 &&
         Has(lines[1], "Arg: SvmExecInfo0, Object: " + StreamAddress(g_FineSvm + 8) +
                           ", Offset: 8, Type: FineGrainedSVM, Size: 16") &&
         g_SvmCopies == 2));

  g_NewReadStatus = CL_SUBMITTED;
  fixture.Launch(Kernel(0), 7);
  g_QueriesUntilComplete = 1;
  clSVMFreeCommand free(1, FAKE_CONTEXT, g_FineSvm);
  fixture.layer->Pre(free);
  lines = Lines(fixture.path);
  UNSCOPED_INFO("clSVMFree waits for the reads of the allocation in flight");
  CHECK((lines.size() == 3 && Has(lines[2], "Key: 7") && Has(lines[2], "Hash")));
  g_NewReadStatus = CL_COMPLETE;
  fixture.layer->Post(free);
  fixture.layer->Post(argument);
  fixture.Launch(Kernel(0), 8);
  UNSCOPED_INFO("an address in freed memory is no longer read");
  CHECK(Lines(fixture.path).size() == 3);
}

// clEnqueueSVMFree of memory whose reads did not complete, after a launch that waits for a user
// event the application sets after the free.
void TestEnqueuedSvmFree() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("svm_enqueued_free.yml", config);
  clSVMAllocCommand fine(1, FAKE_CONTEXT, CL_MEM_SVM_FINE_GRAIN_BUFFER, sizeof(g_FineSvm), 0);
  fine.m_Return.Value = reinterpret_cast<uintptr_t>(g_FineSvm);
  fixture.layer->Post(fine);
  clSetKernelArgSVMPointerCommand argument(1, Kernel(0), 0, g_FineSvm);
  argument.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(argument);
  g_NewReadStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 5);
  void* pointers[] = {g_FineSvm};
  clEnqueueSVMFreeCommand sameQueue(1, Queue(0), 1, pointers, nullptr, nullptr, 0, nullptr);
  sameQueue.m_command_queue.Key = 1000;
  fixture.layer->Pre(sameQueue);
  UNSCOPED_INFO("a free enqueued to the queue of the reads neither waits nor enqueues a barrier");
  CHECK((Lines(fixture.path).empty() && g_Barriers == 0));
  clEnqueueSVMFreeCommand otherQueue(1, Queue(1), 1, pointers, nullptr, nullptr, 0, nullptr);
  otherQueue.m_command_queue.Key = 1001;
  fixture.layer->Pre(otherQueue);
  UNSCOPED_INFO("a free enqueued to another queue waits for the reads through a barrier");
  CHECK((Lines(fixture.path).empty() && g_Barriers == 1 && g_BarrierWaitList.size() == 1 &&
         g_Events.count(g_BarrierWaitList[0]) == 1 && g_BarrierWaitList[0] != g_LastMarker));
  g_BarrierResult = CL_INVALID_VALUE;
  g_QueriesUntilComplete = 1;
  fixture.layer->Pre(otherQueue);
  UNSCOPED_INFO("a free whose barrier the driver refuses waits for the reads");
  CHECK((Lines(fixture.path).size() == 1 && Has(Lines(fixture.path)[0], "Key: 5,")));
}

void TestFreeInCallback() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("free_in_callback.yml", config);
  clSVMAllocCommand fine(1, FAKE_CONTEXT, CL_MEM_SVM_FINE_GRAIN_BUFFER, sizeof(g_FineSvm), 0);
  fine.m_Return.Value = reinterpret_cast<uintptr_t>(g_FineSvm);
  fixture.layer->Post(fine);
  clSetKernelArgSVMPointerCommand argument(1, Kernel(0), 0, g_FineSvm);
  argument.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(argument);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 1, Mem(0), 10);
  g_NewReadStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 5);
  void* pointers[] = {g_FineSvm};
  clEnqueueSVMFreeCommand freeCommand(1, Queue(1), 1, pointers, nullptr, nullptr, 0, nullptr);
  freeCommand.m_command_queue.Key = 1001;
  fixture.layer->Pre(freeCommand);
  // The first read ended, the second did not.
  const std::vector<cl_event> reads = g_BarrierWaitList;
  const bool twoReads = reads.size() == 2;
  if (twoReads) {
    g_Events[reads[0]] = CL_COMPLETE;
  }
  g_BarrierWaitList.clear();
  g_InApplicationCallback = true;
  fixture.layer->Pre(freeCommand);
  g_InApplicationCallback = false;
  UNSCOPED_INFO(
      "a free in a callback leaves all reads of a launch while one did not end, and waits for "
      "them through a barrier");
  CHECK((twoReads && g_BarrierWaitList == reads && Lines(fixture.path).empty()));
  CompleteReads();
  OtherCommand(*fixture.layer);
  UNSCOPED_INFO("so that each of them is waited for before it is hashed");
  CHECK((Lines(fixture.path).size() == 2 && g_Waits == 2));
}

void TestFineGrainedSvmInPlayer() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("svm_fine_player.yml", config, true);
  clSVMAllocCommand fine(1, FAKE_CONTEXT, CL_MEM_SVM_FINE_GRAIN_BUFFER, sizeof(g_FineSvm), 0);
  fine.m_Return.Value = 0x7000;
  fixture.layer->Post(fine);
  clSetKernelArgSVMPointerCommand argument(1, Kernel(0), 0, nullptr);
  argument.m_arg_value.Value = 0x7004;
  argument.m_arg_value.Replayed = g_FineSvm + 4;
  argument.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(argument);
  fixture.Launch(Kernel(0), 5);
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("the player names fine-grained SVM by the address of the stream and reads the "
                "allocation of the replay");
  CHECK((lines.size() == 1 &&
         Has(lines[0], "Object: 0x0000000000007004, Offset: 4, Type: FineGrainedSVM") &&
         g_SvmCopies == 1));
}

void TestStreamAddressesInPlayer() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("usm_player.yml", config, true);
  std::memset(g_Usm, 0, sizeof(g_Usm));
  std::memcpy(g_Usm, &REPLAYED_ADDRESS, sizeof(REPLAYED_ADDRESS));
  clSetKernelArgMemPointerINTELCommand usm(1, Kernel(0), 0, nullptr);
  usm.m_arg_value.Value = 0x5000;
  usm.m_arg_value.Replayed = g_Usm;
  usm.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(usm);
  fixture.Launch(Kernel(0), 5);
  std::vector<uint8_t> expected(sizeof(g_Usm));
  std::memcpy(expected.data(), &STREAM_ADDRESS, sizeof(STREAM_ADDRESS));
  const auto lines = Lines(fixture.path);
  UNSCOPED_INFO("the player names the allocation by the address of the stream and hashes the "
                "addresses of the stream");
  CHECK((lines.size() == 1 && Has(lines[0], "Object: 0x0000000000005000, Offset: 0") &&
         Has(lines[0], "Hash: " + Hex(expected))));

  std::memcpy(g_Usm, &AMBIGUOUS_ADDRESS, sizeof(AMBIGUOUS_ADDRESS));
  fixture.Launch(Kernel(0), 6);
  const auto ambiguous = Lines(fixture.path);
  UNSCOPED_INFO("an argument with a word that may be either of two addresses of the stream is not "
                "compared");
  CHECK((ambiguous.size() == 2 && Has(ambiguous[1], "Key: 6,") &&
         Has(ambiguous[1], "Offset: 0, Skipped: AmbiguousAddress}")));
}

void TestReads() {
  DumpConfig config;
  config.Reads = true;
  const std::vector<uint8_t> bytes = {5, 6, 7, 8};

  {
    Fixture fixture("reads_recorder.yml", config, false);
    clEnqueueReadBufferCommand read(1, Queue(), Mem(0), CL_TRUE, 2, 4,
                                    const_cast<uint8_t*>(bytes.data()), 0, nullptr);
    read.m_ptr.InHostMemory = true;
    read.m_Key = 40;
    read.m_buffer.Key = 12;
    read.m_Return.Value = CL_SUCCESS;
    fixture.layer->Post(read);
    const auto lines = Lines(fixture.path);
    UNSCOPED_INFO("the recorder reads the memory of the application");
    CHECK((lines.size() == 1 &&
           Has(lines[0], "Kind: Read, Key: 40, Command: clEnqueueReadBuffer, "
                         "Object: O12, Offset: 2, Size: 4") &&
           Has(lines[0], "Hash: " + Hex(bytes))));

    clEnqueueReadBufferCommand failed(1, Queue(), Mem(0), CL_TRUE, 0, 4,
                                      const_cast<uint8_t*>(bytes.data()), 0, nullptr);
    failed.m_ptr.InHostMemory = true;
    failed.m_Return.Value = CL_INVALID_VALUE;
    fixture.layer->Post(failed);
    UNSCOPED_INFO("a read that failed is not recorded");
    CHECK(Lines(fixture.path).size() == 1);

    // Any value other than CL_FALSE blocks.
    clEnqueueReadBufferCommand otherTrue(1, Queue(), Mem(0), 2, 0, 4,
                                         const_cast<uint8_t*>(bytes.data()), 0, nullptr);
    otherTrue.m_ptr.InHostMemory = true;
    otherTrue.m_Key = 44;
    otherTrue.m_Return.Value = CL_SUCCESS;
    fixture.layer->Post(otherTrue);
    const auto blocking = Lines(fixture.path);
    UNSCOPED_INFO("a read with a blocking value other than CL_TRUE is recorded");
    CHECK((blocking.size() == 2 && Has(blocking[1], "Kind: Read, Key: 44,") && g_Markers == 0 &&
           g_Enqueued.empty()));
  }

  {
    Fixture fixture("reads_player.yml", config, true);
    clEnqueueReadBufferCommand read(1, Queue(), Mem(0), CL_TRUE, 0, 4, nullptr, 0, nullptr);
    read.m_ptr.Value = 0x1234;
    read.m_ptr.InHostMemory = true;
    read.m_Key = 41;
    read.m_Return.Value = CL_SUCCESS;
    fixture.layer->Post(read);
    UNSCOPED_INFO("the player has no memory when it does not execute");
    CHECK(Lines(fixture.path).empty());
    read.m_HostMemory = bytes.data();
    read.m_HostMemorySize = bytes.size();
    fixture.layer->Post(read);
    const auto lines = Lines(fixture.path);
    UNSCOPED_INFO("the player reads the memory of the replayed command");
    CHECK((lines.size() == 1 && Has(lines[0], "Hash: " + Hex(bytes))));

    std::vector<uint8_t> words(16);
    std::memcpy(words.data(), &REPLAYED_ADDRESS, sizeof(REPLAYED_ADDRESS));
    clEnqueueReadBufferCommand addresses(1, Queue(), Mem(0), CL_TRUE, 8, words.size(), nullptr, 0,
                                         nullptr);
    addresses.m_ptr.Value = 0x1234;
    addresses.m_ptr.InHostMemory = true;
    addresses.m_Key = 42;
    addresses.m_Return.Value = CL_SUCCESS;
    addresses.m_HostMemory = words.data();
    addresses.m_HostMemorySize = words.size();
    g_StreamAddressSources.clear();
    fixture.layer->Post(addresses);
    std::vector<uint8_t> expected(words.size());
    std::memcpy(expected.data(), &STREAM_ADDRESS, sizeof(STREAM_ADDRESS));
    const auto mapped = Lines(fixture.path);
    UNSCOPED_INFO(
        "the player hashes the addresses of the stream in a read of a buffer, aligned in it");
    CHECK((mapped.size() == 2 && Has(mapped[1], "Hash: " + Hex(expected)) &&
           g_StreamAddressSources == std::vector<uintptr_t>{8} &&
           words[0] == static_cast<uint8_t>(REPLAYED_ADDRESS)));

    const size_t bufferOrigin[3] = {8, 1, 0};
    const size_t hostOrigin[3] = {0, 0, 0};
    const size_t region[3] = {8, 2, 1};
    clEnqueueReadBufferRectCommand rect(1, Queue(), Mem(0), CL_TRUE, bufferOrigin, hostOrigin,
                                        region, 32, 0, 8, 0, nullptr, 0, nullptr);
    rect.m_ptr.Value = 0x1234;
    rect.m_ptr.InHostMemory = true;
    rect.m_Return.Value = CL_SUCCESS;
    rect.m_HostMemory = words.data();
    rect.m_HostMemorySize = words.size();
    g_StreamAddressSources.clear();
    fixture.layer->Post(rect);
    UNSCOPED_INFO("the rows of a rectangle are aligned at their places in the buffer");
    CHECK((Lines(fixture.path).size() == 3 &&
           g_StreamAddressSources == std::vector<uintptr_t>{40, 72}));

    std::memcpy(words.data() + 8, &AMBIGUOUS_ADDRESS, sizeof(AMBIGUOUS_ADDRESS));
    addresses.m_Key = 43;
    fixture.layer->Post(addresses);
    const auto ambiguous = Lines(fixture.path);
    UNSCOPED_INFO(
        "a read with a word that may be either of two addresses of the stream is not compared");
    CHECK((ambiguous.size() == 4 &&
           Has(ambiguous[3], "Key: 43, Command: clEnqueueReadBuffer, Object: O") &&
           Has(ambiguous[3], "Offset: 8, Skipped: AmbiguousAddress}")));
  }

  {
    // A rectangle of 2 x 2 bytes at the origin 1, in rows 4 bytes apart: the padding does not
    // count, so memory that differs only there has the same hash.
    Fixture fixture("reads_rect.yml", config, false);
    std::vector<uint8_t> first = {0, 1, 2, 9, 9, 3, 4, 9};
    std::vector<uint8_t> second = {7, 1, 2, 8, 8, 3, 4, 6};
    const size_t bufferOrigin[3] = {0, 0, 0};
    const size_t hostOrigin[3] = {1, 0, 0};
    const size_t region[3] = {2, 2, 1};
    for (std::vector<uint8_t>* memory : {&first, &second}) {
      clEnqueueReadBufferRectCommand read(1, Queue(), Mem(0), CL_TRUE, bufferOrigin, hostOrigin,
                                          region, 0, 0, 4, 0, memory->data(), 0, nullptr);
      read.m_ptr.InHostMemory = true;
      read.m_Return.Value = CL_SUCCESS;
      fixture.layer->Post(read);
    }
    const auto lines = Lines(fixture.path);
    UNSCOPED_INFO("a rectangle is hashed by its rows");
    CHECK((lines.size() == 2 && Has(lines[0], "Size: 4") &&
           Has(lines[0], "Hash: " + Hex({1, 2, 3, 4}))));
    UNSCOPED_INFO("the padding around a rectangle is not part of the hash");
    CHECK((lines.size() == 2 && Has(lines[1], "Hash: " + Hex({1, 2, 3, 4}))));
  }
}

template <typename ReadCommand>
void Succeeded(ReadCommand& command, uint64_t key) {
  command.m_Key = key;
  command.m_command_queue.Key = 1000;
  command.m_Return.Value = CL_SUCCESS;
}

void TestReadsReadAgain() {
  DumpConfig config;
  config.Reads = true;
  std::vector<uint8_t> host(16, 0);

  {
    Fixture fixture("reads_again.yml", config, false);
    g_Objects[Mem(0)].Bytes = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11};
    g_NewReadStatus = CL_QUEUED;
    clEnqueueReadBufferCommand nonBlocking(1, Queue(), Mem(0), CL_FALSE, 2, 4, host.data(), 0,
                                           nullptr);
    nonBlocking.m_ptr.InHostMemory = true;
    nonBlocking.m_buffer.Key = 12;
    Succeeded(nonBlocking, 60);
    fixture.layer->Post(nonBlocking);
    UNSCOPED_INFO("a read that does not block is read again after a marker, without blocking");
    CHECK((g_Markers == 1 && g_ReadsAfterMarker == 1 && g_BlockingReads == 0 &&
           Lines(fixture.path).empty()));
    CompleteReads();
    OtherCommand(*fixture.layer);
    auto lines = Lines(fixture.path);
    UNSCOPED_INFO("its entry is written once the read again completed");
    CHECK((lines.size() == 1 &&
           Has(lines[0], "Kind: Read, Key: 60, Command: clEnqueueReadBuffer, Object: O12, "
                         "Offset: 2, Size: 4") &&
           Has(lines[0], "Hash: " + Hex({2, 3, 4, 5}))));
    UNSCOPED_INFO("and the events are released");
    CHECK(g_Events.empty());

    g_NewReadStatus = CL_COMPLETE;
    clEnqueueReadBufferCommand intoAllocation(1, Queue(), Mem(0), CL_TRUE, 0, 4, nullptr, 0,
                                              nullptr);
    intoAllocation.m_ptr.Value = 0x5000;
    intoAllocation.m_buffer.Key = 12;
    Succeeded(intoAllocation, 61);
    fixture.layer->Post(intoAllocation);
    OtherCommand(*fixture.layer);
    lines = Lines(fixture.path);
    UNSCOPED_INFO("a read into shared virtual or unified shared memory is read again");
    CHECK((lines.size() == 2 && Has(lines[1], "Key: 61, Command: clEnqueueReadBuffer") &&
           Has(lines[1], "Hash: " + Hex({0, 1, 2, 3}))));

    // Rows of 4 bytes in the buffer: the rectangle of 2 x 2 bytes at (1, 1) is 5, 6, 9, 10.
    const size_t bufferOrigin[3] = {1, 1, 0};
    const size_t hostOrigin[3] = {0, 0, 0};
    const size_t region[3] = {2, 2, 1};
    clEnqueueReadBufferRectCommand rect(1, Queue(), Mem(0), CL_FALSE, bufferOrigin, hostOrigin,
                                        region, 4, 0, 0, 0, host.data(), 0, nullptr);
    rect.m_ptr.InHostMemory = true;
    rect.m_buffer.Key = 12;
    Succeeded(rect, 62);
    fixture.layer->Post(rect);
    OtherCommand(*fixture.layer);
    lines = Lines(fixture.path);
    UNSCOPED_INFO("a rectangle is read again by its rows");
    CHECK((lines.size() == 3 &&
           Has(lines[2], "Key: 62, Command: clEnqueueReadBufferRect, Object: O12, Offset: 0, "
                         "Size: 4") &&
           Has(lines[2], "Hash: " + Hex({5, 6, 9, 10}))));

    FakeObject& image = g_Objects[Mem(1)];
    image.Type = CL_MEM_OBJECT_IMAGE2D;
    image.Width = 2;
    image.Height = 1;
    image.Bytes = {1, 2, 3, 4, 5, 6, 7, 8};
    const size_t imageOrigin[3] = {0, 0, 0};
    const size_t imageRegion[3] = {2, 1, 1};
    clEnqueueReadImageCommand readImage(1, Queue(), Mem(1), CL_FALSE, imageOrigin, imageRegion, 0,
                                        0, host.data(), 0, nullptr);
    readImage.m_ptr.InHostMemory = true;
    readImage.m_image.Key = 13;
    Succeeded(readImage, 63);
    fixture.layer->Post(readImage);
    OtherCommand(*fixture.layer);
    lines = Lines(fixture.path);
    UNSCOPED_INFO("an image is read again");
    CHECK((lines.size() == 4 &&
           Has(lines[3], "Key: 63, Command: clEnqueueReadImage, Object: O13, Offset: 0, "
                         "Size: 8") &&
           Has(lines[3], "Hash: " + Hex(image.Bytes))));

    clEnqueueReadBufferCommand outside(1, Queue(), Mem(0), CL_FALSE, 10, 4, host.data(), 0,
                                       nullptr);
    outside.m_ptr.InHostMemory = true;
    outside.m_buffer.Key = 12;
    Succeeded(outside, 64);
    fixture.layer->Post(outside);
    lines = Lines(fixture.path);
    UNSCOPED_INFO("a read again that the driver refuses is an entry with the error");
    CHECK((lines.size() == 5 && Has(lines[4], "Key: 64, Command: clEnqueueReadBuffer") &&
           Has(lines[4], "Error: " + std::to_string(CL_INVALID_VALUE) + "}")));

    g_NewReadStatus = CL_RUNNING;
    clEnqueueReadBufferCommand last(1, Queue(), Mem(0), CL_FALSE, 0, 4, host.data(), 0, nullptr);
    last.m_ptr.InHostMemory = true;
    last.m_buffer.Key = 12;
    Succeeded(last, 65);
    fixture.layer->Post(last);
    UNSCOPED_INFO("a read again that did not complete is counted at the exit");
    CHECK(fixture.layer->Drain(std::chrono::milliseconds(0)) == 1);
    lines = Lines(fixture.path);
    UNSCOPED_INFO("and its entry says it is not dumped");
    CHECK((lines.size() == 6 && Has(lines[5], "Key: 65, Command: clEnqueueReadBuffer, Object: O12, "
                                              "Offset: 0, Skipped: NotCompleteAtExit}")));
  }

  {
    Fixture fixture("reads_again_out_of_order.yml", config, false);
    g_QueueProperties = CL_QUEUE_OUT_OF_ORDER_EXEC_MODE_ENABLE;
    g_Objects[Mem(0)].Bytes = {1, 2, 3, 4};
    clEnqueueReadBufferCommand read(1, Queue(), Mem(0), CL_FALSE, 0, 4, host.data(), 0, nullptr);
    read.m_ptr.InHostMemory = true;
    read.m_buffer.Key = 12;
    Succeeded(read, 70);
    fixture.layer->Post(read);
    auto lines = Lines(fixture.path);
    UNSCOPED_INFO("on an out-of-order queue, a read without an event is skipped");
    CHECK((g_Enqueued.empty() && lines.size() == 1 &&
           Has(lines[0], "Key: 70, Command: clEnqueueReadBuffer, Object: O12, Offset: 0, "
                         "Skipped: OutOfOrderNoEvent}")));
    cl_event event = ApplicationEvent(0);
    read.m_event.Capture(&event, 1);
    read.m_Key = 71;
    fixture.layer->Post(read);
    OtherCommand(*fixture.layer);
    lines = Lines(fixture.path);
    UNSCOPED_INFO("one with an event is read again after it, and a barrier after that");
    CHECK((g_ReadsAfterLaunch == 1 && g_Enqueued == "RB" && lines.size() == 2 &&
           Has(lines[1], "Key: 71,") && Has(lines[1], "Hash: " + Hex({1, 2, 3, 4})) &&
           ApplicationEventsReleased()));
  }

  {
    Fixture fixture("reads_again_player.yml", config, true);
    std::vector<uint8_t> words(24);
    std::memcpy(words.data() + 8, &REPLAYED_ADDRESS, sizeof(REPLAYED_ADDRESS));
    g_Objects[Mem(0)].Bytes = words;
    clEnqueueReadBufferCommand read(1, Queue(), Mem(0), CL_FALSE, 8, 16, nullptr, 0, nullptr);
    read.m_ptr.Value = 0x1234;
    read.m_ptr.InHostMemory = true;
    Succeeded(read, 80);
    g_StreamAddressSources.clear();
    fixture.layer->Post(read);
    OtherCommand(*fixture.layer);
    std::vector<uint8_t> expected(16);
    std::memcpy(expected.data(), &STREAM_ADDRESS, sizeof(STREAM_ADDRESS));
    const auto lines = Lines(fixture.path);
    UNSCOPED_INFO(
        "the player hashes the addresses of the stream in a read again, aligned in the buffer");
    CHECK((lines.size() == 1 && Has(lines[0], "Hash: " + Hex(expected)) &&
           g_StreamAddressSources == std::vector<uintptr_t>{8}));
  }
}

void TestMapReads() {
  DumpConfig config;
  config.Reads = true;
  std::vector<uint8_t> bytes = {5, 6, 7, 8};
  const auto map = [&bytes](cl_bool blocking, cl_map_flags flags) {
    clEnqueueMapBufferCommand command(1, Queue(), Mem(0), blocking, flags, 2, 4, 0, nullptr);
    command.m_Key = 50;
    command.m_buffer.Key = 12;
    command.m_Return.Value = reinterpret_cast<uintptr_t>(bytes.data());
    return command;
  };

  {
    Fixture fixture("map_reads_recorder.yml", config, false);
    auto read = map(CL_TRUE, CL_MAP_READ | CL_MAP_WRITE);
    fixture.layer->Post(read);
    const auto lines = Lines(fixture.path);
    UNSCOPED_INFO("the recorder reads the region a blocking map for reading returned");
    CHECK((lines.size() == 1 &&
           Has(lines[0], "Kind: Read, Key: 50, Command: clEnqueueMapBuffer, "
                         "Object: O12, Offset: 2, Size: 4") &&
           Has(lines[0], "Hash: " + Hex(bytes))));

    auto write = map(CL_TRUE, CL_MAP_WRITE);
    fixture.layer->Post(write);
    auto failed = map(CL_TRUE, CL_MAP_READ);
    const cl_int error = CL_MAP_FAILURE;
    failed.m_errcode_ret = ArrayArgument<cl_int>(&error, 1);
    failed.m_Return.Value = 0;
    fixture.layer->Post(failed);
    UNSCOPED_INFO("a map that is not for reading or failed is not recorded");
    CHECK(Lines(fixture.path).size() == 1);
  }

  {
    Fixture fixture("map_reads_non_blocking.yml", config, false);
    // The markers after the maps start with this status.
    g_LaunchStatus = CL_QUEUED;
    auto first = map(CL_FALSE, CL_MAP_READ | CL_MAP_WRITE);
    fixture.layer->Post(first);
    OtherCommand(*fixture.layer);
    UNSCOPED_INFO(
        "the region of a map that does not block is not recorded before the map completed");
    CHECK((g_Markers == 1 && Lines(fixture.path).empty()));
    CompleteReads();
    OtherCommand(*fixture.layer);
    auto lines = Lines(fixture.path);
    UNSCOPED_INFO("but once it completed, which a marker after it shows");
    CHECK((lines.size() == 1 &&
           Has(lines[0], "Kind: Read, Key: 50, Command: clEnqueueMapBuffer, "
                         "Object: O12, Offset: 2, Size: 4") &&
           Has(lines[0], "Hash: " + Hex(bytes)) && g_Events.empty()));

    cl_event event = ApplicationEvent(0);
    g_ApplicationStatus[event] = CL_SUBMITTED;
    auto second = map(CL_FALSE, CL_MAP_READ);
    second.m_Key = 52;
    second.m_event.Capture(&event, 1);
    fixture.layer->Post(second);
    OtherCommand(*fixture.layer);
    UNSCOPED_INFO("a map with an event waits for it, with no marker");
    CHECK((g_Markers == 1 && Lines(fixture.path).size() == 1));
    g_ApplicationStatus[event] = CL_COMPLETE;
    OtherCommand(*fixture.layer);
    lines = Lines(fixture.path);
    UNSCOPED_INFO("and is recorded once it completed");
    CHECK((lines.size() == 2 && Has(lines[1], "Key: 52,") && ApplicationEventsReleased()));

    auto third = map(CL_FALSE, CL_MAP_READ);
    third.m_Key = 53;
    fixture.layer->Post(third);
    std::vector<uint8_t> other(4);
    auto fourth = map(CL_FALSE, CL_MAP_READ);
    fourth.m_Key = 54;
    fourth.m_Return.Value = reinterpret_cast<uintptr_t>(other.data());
    fixture.layer->Post(fourth);
    clEnqueueUnmapMemObjectCommand unmap(1, Queue(), Mem(0), bytes.data(), 0, nullptr);
    unmap.m_memobj.Key = 12;
    fixture.layer->Pre(unmap);
    lines = Lines(fixture.path);
    UNSCOPED_INFO("a region unmapped before the map completed is skipped");
    CHECK((lines.size() == 3 &&
           Has(lines[2], "Key: 53, Command: clEnqueueMapBuffer, Object: O12, Offset: 2, "
                         "Skipped: NotCompleteAtUnmap}")));
    UNSCOPED_INFO("the maps of other regions are not counted at the exit");
    CHECK(fixture.layer->Drain(std::chrono::milliseconds(0)) == 0);
    lines = Lines(fixture.path);
    UNSCOPED_INFO("but written, saying they did not complete");
    CHECK((lines.size() == 4 && Has(lines[3], "Key: 54,") &&
           Has(lines[3], "Skipped: NotCompleteAtExit}") && g_Events.empty()));
  }

  {
    Fixture fixture("svm_map_reads.yml", config, false);
    std::vector<uint8_t> svm = {9, 8, 7, 6};
    clEnqueueSVMMapCommand command(1, Queue(), CL_TRUE, CL_MAP_READ, svm.data(), svm.size(), 0,
                                   nullptr);
    command.m_Key = 55;
    command.m_Return.Value = CL_SUCCESS;
    fixture.layer->Post(command);
    const auto lines = Lines(fixture.path);
    UNSCOPED_INFO("the recorder reads the region of shared virtual memory a blocking map returned");
    CHECK((lines.size() == 1 &&
           Has(lines[0], "Kind: Read, Key: 55, Command: clEnqueueSVMMap, Object: " +
                             StreamAddress(svm.data()) + ", Offset: 0, Size: 4") &&
           Has(lines[0], "Hash: " + Hex(svm))));
  }

  {
    Fixture fixture("svm_map_reads_player.yml", config, true);
    std::vector<uint8_t> words(16);
    std::memcpy(words.data(), &REPLAYED_ADDRESS, sizeof(REPLAYED_ADDRESS));
    clEnqueueSVMMapCommand command(1, Queue(), CL_FALSE, CL_MAP_READ, nullptr, words.size(), 0,
                                   nullptr);
    command.m_svm_ptr.Value = 0x7000;
    command.m_svm_ptr.Replayed = words.data();
    command.m_Key = 56;
    command.m_Return.Value = CL_SUCCESS;
    fixture.layer->Post(command);
    g_StreamAddressSources.clear();
    OtherCommand(*fixture.layer);
    std::vector<uint8_t> expected(words.size());
    std::memcpy(expected.data(), &STREAM_ADDRESS, sizeof(STREAM_ADDRESS));
    const auto lines = Lines(fixture.path);
    UNSCOPED_INFO(
        "the player records the region of shared virtual memory once the map completed, with "
        "the addresses of the stream");
    CHECK((lines.size() == 1 && Has(lines[0], "Object: 0x0000000000007000, Offset: 0, Size: 16") &&
           Has(lines[0], "Hash: " + Hex(expected)) &&
           g_StreamAddressSources ==
               std::vector<uintptr_t>{reinterpret_cast<uintptr_t>(words.data())}));
  }

  {
    Fixture fixture("map_reads_player.yml", config, true);
    auto read = map(CL_TRUE, CL_MAP_READ);
    fixture.layer->Post(read);
    UNSCOPED_INFO("the player has no region when the map did not complete");
    CHECK(Lines(fixture.path).empty());
    const std::vector<uint8_t> replayed = {1, 2, 3, 4};
    read.m_HostMemory = replayed.data();
    read.m_HostMemorySize = replayed.size();
    fixture.layer->Post(read);
    const auto lines = Lines(fixture.path);
    UNSCOPED_INFO("the player reads the region the replayed map returned");
    CHECK((lines.size() == 1 && Has(lines[0], "Hash: " + Hex(replayed))));
    auto failed = map(CL_FALSE, CL_MAP_READ);
    failed.m_Return.Value = 0;
    failed.m_HostMemory = replayed.data();
    failed.m_HostMemorySize = replayed.size();
    fixture.layer->Post(failed);
    OtherCommand(*fixture.layer);
    UNSCOPED_INFO("the player does not read the region of a map that failed when recorded");
    CHECK((Lines(fixture.path).size() == 1 && g_Markers == 0));
  }

  {
    // A 2 x 2 image of 4-byte pixels mapped with rows 12 bytes apart: the padding does not count.
    Fixture fixture("map_reads_image.yml", config, false);
    FakeObject& image = g_Objects[Mem(1)];
    image.Type = CL_MEM_OBJECT_IMAGE2D;
    image.Width = 2;
    image.Height = 2;
    image.ElementSize = 4;
    std::vector<uint8_t> mapped(24, 9);
    std::vector<uint8_t> pixels;
    for (size_t row = 0; row < 2; ++row) {
      for (size_t i = 0; i < 8; ++i) {
        mapped[row * 12 + i] = static_cast<uint8_t>(row * 8 + i);
        pixels.push_back(static_cast<uint8_t>(row * 8 + i));
      }
    }
    const size_t origin[3] = {0, 0, 0};
    const size_t region[3] = {2, 2, 1};
    clEnqueueMapImageCommand read(1, Queue(), Mem(1), CL_TRUE, CL_MAP_READ, origin, region, 0,
                                  nullptr);
    read.m_Key = 51;
    read.m_image.Key = 13;
    const uint64_t rowPitch = 12;
    read.m_image_row_pitch = ArrayArgument<uint64_t>(&rowPitch, 1);
    read.m_Return.Value = reinterpret_cast<uintptr_t>(mapped.data());
    fixture.layer->Post(read);
    const auto lines = Lines(fixture.path);
    UNSCOPED_INFO("a mapped region of an image is hashed by its rows");
    CHECK((lines.size() == 1 &&
           Has(lines[0], "Command: clEnqueueMapImage, Object: O13, Offset: 0, Size: 16") &&
           Has(lines[0], "Hash: " + Hex(pixels))));
  }
}

void TestRawData() {
  DumpConfig config;
  config.Kernels = "+";
  config.RawData = true;
  Fixture fixture("raw.yml", config);
  g_Objects[Mem(0)].Bytes = {1, 2, 3};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.Launch(Kernel(0), 77);
  std::ifstream file(fixture.path + ".data/K77_A0.bin", std::ios::binary);
  const std::string content((std::istreambuf_iterator<char>(file)),
                            std::istreambuf_iterator<char>());
  UNSCOPED_INFO("the bytes are written to a file");
  CHECK(content == std::string("\x01\x02\x03", 3));
}

// Whether the file starts as `signature` does.
bool StartsWith(const std::filesystem::path& path, const std::string& signature) {
  std::ifstream file(path, std::ios::binary);
  std::string start(signature.size(), '\0');
  file.read(start.data(), static_cast<std::streamsize>(start.size()));
  return file && start == signature;
}

const std::string PNG_SIGNATURE("\x89PNG\r\n\x1a\n", 8);

void TestImageFiles() {
  DumpConfig config;
  config.Kernels = "+";
  config.Reads = true;
  config.Images = true;
  {
    Fixture fixture("images.yml", config);
    const std::filesystem::path data = fixture.path + ".data";
    for (const char* name : {"command_77_image_O10.png", "command_78_image_O12.png",
                             "command_90_image_O11_array_3.png", "command_90_image_O11_array_4.png",
                             "command_90_image_O11_array_5.png"}) {
      std::filesystem::remove(data / name);
    }
    FakeObject& image = g_Objects[Mem(0)];
    image.Type = CL_MEM_OBJECT_IMAGE2D;
    image.Width = 2;
    image.Height = 1;
    image.Format = {CL_BGRA, CL_UNORM_INT8};
    image.Bytes = {1, 2, 3, 4, 5, 6, 7, 8};
    fixture.SetObject(Kernel(0), 0, Mem(0), 10);
    fixture.Launch(Kernel(0), 77);
    UNSCOPED_INFO("a 2D image argument is written to a PNG file named as resource dumps are");
    CHECK(StartsWith(data / "command_77_image_O10.png", PNG_SIGNATURE));

    FakeObject& integers = g_Objects[Mem(2)];
    integers.Type = CL_MEM_OBJECT_IMAGE2D;
    integers.Width = 1;
    integers.Height = 1;
    integers.Format = {CL_RGBA, CL_UNSIGNED_INT8};
    integers.Bytes = {1, 2, 3, 4};
    fixture.SetObject(Kernel(1), 0, Mem(2), 12);
    fixture.Launch(Kernel(1), 78);
    UNSCOPED_INFO("an image of integers, which has no conversion, is written to no file");
    CHECK(!std::filesystem::exists(data / "command_78_image_O12.png"));

    // Two layers of a 2D image array, from layer 3.
    FakeObject& array = g_Objects[Mem(1)];
    array.Type = CL_MEM_OBJECT_IMAGE2D_ARRAY;
    std::vector<uint8_t> texels(16, 200);
    const size_t origin[3] = {0, 0, 3};
    const size_t region[3] = {2, 1, 2};
    clEnqueueReadImageCommand read(1, Queue(), Mem(1), CL_TRUE, origin, region, 0, 0, texels.data(),
                                   0, nullptr);
    read.m_ptr.InHostMemory = true;
    read.m_image.Key = 11;
    Succeeded(read, 90);
    fixture.layer->Post(read);
    UNSCOPED_INFO("each layer that a read of a 2D image array got is a file");
    CHECK((StartsWith(data / "command_90_image_O11_array_3.png", PNG_SIGNATURE) &&
           StartsWith(data / "command_90_image_O11_array_4.png", PNG_SIGNATURE) &&
           !std::filesystem::exists(data / "command_90_image_O11_array_5.png")));
    UNSCOPED_INFO("and the entries are written as without image files");
    CHECK(Lines(fixture.path).size() == 3);
  }
  {
    config.ImageFormat = ImageFileFormat::Jpeg;
    Fixture fixture("images_jpeg.yml", config);
    const std::filesystem::path file =
        std::filesystem::path(fixture.path + ".data") / "command_79_image_O10.jpg";
    std::filesystem::remove(file);
    FakeObject& image = g_Objects[Mem(0)];
    image.Type = CL_MEM_OBJECT_IMAGE2D;
    image.Width = 1;
    image.Height = 1;
    image.Bytes = {1, 2, 3, 4};
    fixture.SetObject(Kernel(0), 0, Mem(0), 10);
    fixture.Launch(Kernel(0), 79);
    UNSCOPED_INFO("ImageFormat JPEG writes JPEG files");
    CHECK(StartsWith(file, std::string("\xff\xd8", 2)));
  }
}

void TestImageConversion() {
  std::vector<uint8_t> rgb;
  const uint8_t bgra[4] = {1, 2, 3, 4};
  UNSCOPED_INFO("BGRA is converted to RGB");
  CHECK((ConvertToRgb8({CL_BGRA, CL_UNORM_INT8}, bgra, 1, 1, rgb) &&
         rgb == std::vector<uint8_t>{3, 2, 1}));
  const uint8_t argb[4] = {9, 1, 2, 3};
  UNSCOPED_INFO("ARGB drops alpha");
  CHECK((ConvertToRgb8({CL_ARGB, CL_UNORM_INT8}, argb, 1, 1, rgb) &&
         rgb == std::vector<uint8_t>{1, 2, 3}));
  const float red = 0.5f;
  UNSCOPED_INFO("a single channel of floats is written to red");
  CHECK((ConvertToRgb8({CL_R, CL_FLOAT}, reinterpret_cast<const uint8_t*>(&red), 1, 1, rgb) &&
         rgb == std::vector<uint8_t>{128, 0, 0}));
  const uint16_t one = 0x3c00;
  UNSCOPED_INFO("half floats are clamped to 0-1");
  CHECK((ConvertToRgb8({CL_R, CL_HALF_FLOAT}, reinterpret_cast<const uint8_t*>(&one), 1, 1, rgb) &&
         rgb == std::vector<uint8_t>{255, 0, 0}));
  const int8_t snorm[2] = {-127, 127};
  UNSCOPED_INFO("signed normalized values map from -1-1");
  CHECK(
      (ConvertToRgb8({CL_RG, CL_SNORM_INT8}, reinterpret_cast<const uint8_t*>(snorm), 1, 1, rgb) &&
       rgb == std::vector<uint8_t>{0, 255, 0}));
  const uint32_t packed = (0x3ffu << 20) | (0x200u << 10);
  UNSCOPED_INFO("CL_UNORM_INT_101010 keeps the high bits of each channel");
  CHECK((ConvertToRgb8({CL_RGB, CL_UNORM_INT_101010}, reinterpret_cast<const uint8_t*>(&packed), 1,
                       1, rgb) &&
         rgb == std::vector<uint8_t>{255, 128, 0}));
  UNSCOPED_INFO("integers have no conversion");
  CHECK(!ConvertToRgb8({CL_RGBA, CL_UNSIGNED_INT8}, bgra, 1, 1, rgb));
}

TEST_CASE("OpenCL dump layer records kernel arguments and memory reads", "[OpenCL][dump]") {
  g_WaitStatuses.clear();
  SECTION("Waits for commands") {
    TestWaitsForCommands();
  }
  SECTION("Kernel selection") {
    TestKernelSelection();
  }
  SECTION("Launch numbers") {
    TestLaunchNumbers();
  }
  SECTION("Recorder close") {
    TestRecorderClose();
  }
  SECTION("Launch waiting for application") {
    TestLaunchWaitingForApplication();
  }
  SECTION("Reads that do not complete") {
    TestReadsThatDoNotComplete();
  }
  SECTION("Reads waited for") {
    TestReadsWaitedFor();
  }
  SECTION("Out of order queue") {
    TestOutOfOrderQueue();
  }
  SECTION("In order queue with event") {
    TestInOrderQueueWithEvent();
  }
  SECTION("Marker that fails") {
    TestMarkerThatFails();
  }
  SECTION("Nothing to read") {
    TestNothingToRead();
  }
  SECTION("Queues are independent") {
    TestQueuesAreIndependent();
  }
  SECTION("Exit") {
    TestExit();
  }
  SECTION("Memory limit") {
    TestMemoryLimit();
  }
  SECTION("Object that cannot be allocated") {
    TestObjectThatCannotBeAllocated();
  }
  SECTION("Reads flushed once launch ended") {
    TestReadsFlushedOnceLaunchEnded();
  }
  SECTION("Command during query") {
    TestCommandDuringQuery();
  }
  SECTION("Maps and unmaps during queries") {
    TestMapsAndUnmapsDuringQueries();
  }
  SECTION("Queue release") {
    TestQueueRelease();
  }
  SECTION("Entries left by callbacks") {
    TestEntriesLeftByCallbacks();
  }
  SECTION("Host memory release") {
    TestHostMemoryRelease();
  }
  SECTION("Host memory release and callbacks") {
    TestHostMemoryReleaseAndCallbacks();
  }
  SECTION("Host memory release in player") {
    TestHostMemoryReleaseInPlayer();
  }
  SECTION("Queue that cannot be queried") {
    TestQueueThatCannotBeQueried();
  }
  SECTION("Launch during exit") {
    TestLaunchDuringExit();
  }
  SECTION("Omit read only") {
    TestOmitReadOnly();
  }
  SECTION("Arguments of kernels") {
    TestArgumentsOfKernels();
  }
  SECTION("Image argument") {
    TestImageArgument();
  }
  SECTION("USM argument") {
    TestUsmArgument();
  }
  SECTION("USM exec info") {
    TestUsmExecInfo();
  }
  SECTION("Fine grained SVM") {
    TestFineGrainedSvm();
  }
  SECTION("Enqueued SVM free") {
    TestEnqueuedSvmFree();
  }
  SECTION("Free in callback") {
    TestFreeInCallback();
  }
  SECTION("Fine grained SVM in player") {
    TestFineGrainedSvmInPlayer();
  }
  SECTION("Stream addresses in player") {
    TestStreamAddressesInPlayer();
  }
  SECTION("Reads") {
    TestReads();
  }
  SECTION("Reads read again") {
    TestReadsReadAgain();
  }
  SECTION("Map reads") {
    TestMapReads();
  }
  SECTION("Raw data") {
    TestRawData();
  }
  SECTION("Image files") {
    TestImageFiles();
  }
  SECTION("Image conversion") {
    TestImageConversion();
  }
  for (const cl_int status : g_WaitStatuses) {
    INFO("only a completed event is waited for");
    CHECK(status == CL_COMPLETE);
  }
}

} // namespace
} // namespace gits::opencl

// Follows the free of the memory that g_Followed names. operator new is replaced with it, so that
// what std::free gets came from std::malloc.
void* operator new(std::size_t size) {
  if (void* memory = std::malloc(size != 0 ? size : 1)) {
    return memory;
  }
  throw std::bad_alloc();
}

void operator delete(void* memory) noexcept {
  if (memory != nullptr && memory == gits::opencl::g_Followed) {
    gits::opencl::g_FollowedFreed = true;
  }
  std::free(memory);
}
