// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandsCustom.h"
#include "dumpLayer.h"

#include <xxhash.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <iterator>
#include <map>
#include <memory>
#include <set>
#include <stdexcept>
#include <string>
#include <utility>
#include <vector>

// Checks the dump layer with a driver that is a table of fakes: memory objects that hold bytes.
// It needs no OpenCL driver.

namespace gits::opencl {
namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED " << what << std::endl;
  }
}

struct FakeObject {
  cl_mem_object_type Type{CL_MEM_OBJECT_BUFFER};
  cl_mem_flags Flags{CL_MEM_READ_WRITE};
  std::vector<uint8_t> Bytes;
  size_t ElementSize{4};
  size_t Width{0};
  size_t Height{0};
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
  default:
    return CL_INVALID_VALUE;
  }
}

cl_int CL_API_CALL
FakeGetKernelInfo(cl_kernel, cl_kernel_info name, size_t size, void* value, size_t* sizeRet) {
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
  std::memcpy(ptr, found->second.Bytes.data() + offset, size);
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

PluginDriverFunctions FakeDriver() {
  PluginDriverFunctions driver;
  driver.clGetMemObjectInfo = &FakeGetMemObjectInfo;
  driver.clRetainMemObject = &FakeRetainMemObject;
  driver.clReleaseMemObject = &FakeReleaseMemObject;
  driver.clGetImageInfo = &FakeGetImageInfo;
  driver.clGetKernelInfo = &FakeGetKernelInfo;
  driver.clEnqueueReadBuffer = &FakeReadBuffer;
  driver.clEnqueueReadImage = &FakeReadImage;
  driver.clGetCommandQueueInfo = &FakeGetCommandQueueInfo;
  driver.clEnqueueMarkerWithWaitList = &FakeMarker;
  driver.clEnqueueBarrierWithWaitList = &FakeBarrier;
  driver.clGetEventInfo = &FakeGetEventInfo;
  driver.clRetainEvent = &FakeRetainEvent;
  driver.clReleaseEvent = &FakeReleaseEvent;
  driver.clFlush = &FakeFlush;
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
    path =
        (std::filesystem::temp_directory_path() / (std::string("gits_dump_test_") + name)).string();
    config.Output = path;
    if (config.Kernels.empty()) {
      config.Kernels = "-";
    }
    layer = std::make_unique<DumpLayer>(config, FakeDriver(), isPlayer);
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
  Check("a launch that is not selected writes nothing", Lines(fixture.path).empty());
  fixture.Launch(Kernel(0), 200);
  const auto lines = Lines(fixture.path);
  Check("the selected launch writes an entry for each object argument", lines.size() == 2);
  Check("the layer does not block in its reads", g_BlockingReads == 0);
  if (lines.size() == 2) {
    Check("the entry names the launch, the kernel and the object",
          Has(lines[0], "Kind: Kernel, Key: 200, Launch: 2, Kernel: \"add\", Arg: 0, "
                        "Object: O10, Type: Buffer, Size: 4") &&
              Has(lines[1], "Arg: 1, Object: O11, Type: Buffer, Size: 2"));
    Check("the entry holds the hash of the bytes",
          Has(lines[0], "Hash: " + Hex({1, 2, 3, 4})) && Has(lines[1], "Hash: " + Hex({9, 9})));
  }
  fixture.Launch(Kernel(0), 300);
  Check("a launch after the selected one writes nothing more", Lines(fixture.path).size() == 2);
}

void TestLaunchNumbers() {
  DumpConfig config;
  config.Kernels = "2-3";
  Fixture fixture("numbers.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.Launch(Kernel(0), 100);
  fixture.Launch(Kernel(0), 200, CL_OUT_OF_RESOURCES);
  Check("a selected launch that failed writes nothing", Lines(fixture.path).empty());
  clEnqueueTaskCommand task(1, Queue(), Kernel(0), 0, nullptr);
  task.m_Key = 250;
  task.m_Return.Value = CL_SUCCESS;
  Layer& layer = *fixture.layer;
  layer.Post(task);
  Check("clEnqueueTask writes nothing", Lines(fixture.path).empty());
  fixture.Launch(Kernel(0), 300);
  const auto lines = Lines(fixture.path);
  Check("a failed launch is numbered and clEnqueueTask is not",
        lines.size() == 1 && Has(lines[0], "Key: 300, Launch: 3,"));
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
  Check("a launch that waits does not block the application",
        g_BlockingReads == 0 && g_Events.size() == 3);
  Check("the reads wait for a marker after the launch, which the layer keeps",
        g_Markers == 1 && g_ReadsAfterMarker == 2 && g_Events.count(g_LastMarker) == 1);
  OtherCommand(*fixture.layer);
  Check("nothing is written before the reads complete", Lines(fixture.path).empty());
  CompleteReads();
  OtherCommand(*fixture.layer);
  const auto lines = Lines(fixture.path);
  Check("the entries are written once the reads completed",
        lines.size() == 2 && Has(lines[0], "Key: 100, Launch: 1,") &&
            Has(lines[0], "Hash: " + Hex({1, 2})) && Has(lines[1], "Hash: " + Hex({3})));
  Check("the events of the reads and the marker are released", g_Events.empty());
  Check("nothing is left at the exit", fixture.layer->Drain(std::chrono::milliseconds(0)) == 0);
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
  Check("a later launch of the queue waits for an earlier one", Lines(fixture.path).empty());
  g_Events[first] = CL_OUT_OF_RESOURCES;
  OtherCommand(*fixture.layer);
  auto lines = Lines(fixture.path);
  Check("a read that failed is an entry with the error",
        lines.size() == 2 && Has(lines[0], "Key: 100,") &&
            Has(lines[0], "Error: " + std::to_string(CL_OUT_OF_RESOURCES)) &&
            Has(lines[1], "Key: 200,") && Has(lines[1], "Hash: "));

  g_NewReadStatus = CL_RUNNING;
  fixture.Launch(Kernel(0), 300);
  Check("a launch whose reads did not complete is counted at the exit",
        fixture.layer->Drain(std::chrono::milliseconds(20)) == 1);
  lines = Lines(fixture.path);
  Check("and its entry says it is not dumped",
        lines.size() == 3 && Has(lines[2], "Key: 300,") &&
            Has(lines[2], "Object: O10, Skipped: NotCompleteAtExit}"));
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
  Check("a launch without an event or with a wait list is skipped, enqueueing nothing",
        g_Markers == 0 && g_Barriers == 0 && g_Enqueued.empty() && lines.size() == 4 &&
            Has(lines[0], "Key: 100, Launch: 1,") &&
            Has(lines[0], "Object: O10, Skipped: OutOfOrderNoEvent}") &&
            Has(lines[3], "Key: 200, Launch: 2,") &&
            Has(lines[3], "Object: O11, Skipped: OutOfOrderWaitList}"));

  g_NewReadStatus = CL_QUEUED;
  fixture.LaunchOn(0, Kernel(0), 300, ApplicationEvent(2), nullptr);
  Check("the reads wait for the event of the launch, with no marker",
        g_Markers == 0 && g_ReadsAfterLaunch == 2);
  std::vector<cl_event> reads;
  for (const auto& [event, status] : g_Events) {
    reads.push_back(event);
  }
  std::vector<cl_event> barrierWaitList = g_BarrierWaitList;
  std::sort(barrierWaitList.begin(), barrierWaitList.end());
  Check("a barrier after the reads waits for them only",
        g_Enqueued == "RRB" && barrierWaitList == reads);
  CompleteReads();
  OtherCommand(*fixture.layer);
  lines = Lines(fixture.path);
  Check("and the entries are written once the reads completed",
        lines.size() == 6 && Has(lines[4], "Key: 300,") && Has(lines[4], "Hash: " + Hex({1})));
  Check("the layer releases only the references it took to the events of the application",
        g_EventReferences.size() == 1 && ApplicationEventsReleased());

  g_BarrierResult = CL_OUT_OF_RESOURCES;
  fixture.LaunchOn(0, Kernel(0), 400, ApplicationEvent(3), nullptr);
  CompleteReads();
  OtherCommand(*fixture.layer);
  lines = Lines(fixture.path);
  Check("when the barrier fails, the entries have its error",
        lines.size() == 8 && Has(lines[6], "Key: 400,") &&
            Has(lines[6], "Error: " + std::to_string(CL_OUT_OF_RESOURCES)) &&
            !Has(lines[7], "Hash"));
  Check("the reads after it completed", g_Events.empty());
}

void TestInOrderQueueWithEvent() {
  DumpConfig config;
  config.Kernels = "+";
  Fixture fixture("in_order_event.yml", config);
  g_Objects[Mem(0)].Bytes = {1};
  fixture.SetObject(Kernel(0), 0, Mem(0), 10);
  fixture.LaunchOn(0, Kernel(0), 100, ApplicationEvent(0), ApplicationEvent(1));
  Check("on an in-order queue the reads wait for the event of the launch",
        g_Markers == 0 && g_Barriers == 0 && g_ReadsAfterLaunch == 1 &&
            Lines(fixture.path).size() == 1);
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
  Check("when the marker fails, nothing is read and the entries have its error",
        g_Enqueued.empty() && lines.size() == 1 &&
            Has(lines[0], "Object: O10, Type: Buffer, Error: " +
                              std::to_string(CL_OUT_OF_HOST_MEMORY) + "}"));
  Check("and nothing is pending", fixture.layer->Drain(std::chrono::milliseconds(0)) == 0);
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
  Check("a launch with no object to read enqueues nothing and writes nothing",
        g_Enqueued.empty() && Lines(fixture.path).empty());
  fixture.LaunchOn(0, Kernel(1), 200, ApplicationEvent(1), nullptr);
  Check("a launch whose reads all failed enqueues no barrier and is written at once",
        g_Barriers == 0 && Lines(fixture.path).size() == 1);
  Check("and nothing is pending", fixture.layer->Drain(std::chrono::milliseconds(0)) == 0);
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
  Check("a queue whose reads did not complete does not hold back another",
        lines.size() == 1 && Has(lines[0], "Key: 200,"));
  Check("the launch left is counted at the exit",
        fixture.layer->Drain(std::chrono::milliseconds(0)) == 1);
  Check("after flushing only its queue", g_FlushedQueues == std::set<cl_command_queue>{Queue(0)});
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
  Check("the later launches of a queue wait for its oldest", Lines(fixture.path).empty());
  Check("the exit counts the launch whose reads did not complete",
        fixture.layer->Drain(std::chrono::milliseconds(20)) == 1);
  const auto lines = Lines(fixture.path);
  Check("and writes those after it whose reads completed, and that it is not dumped",
        lines.size() == 3 && Has(lines[0], "Key: 200,") && Has(lines[1], "Key: 300,") &&
            Has(lines[2], "Key: 100,") && Has(lines[2], "Skipped: NotCompleteAtExit}"));
  Check("after flushing the queue once", g_Flushes == 1);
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
  Check("an object larger than the limit is read when nothing is pending", g_Enqueued == "MR");
  fixture.Launch(Kernel(1), 200);
  Check("an object that does not fit while reads are pending is not read, with no marker",
        g_Enqueued == "MR");
  CompleteReads();
  OtherCommand(*fixture.layer);
  g_NewReadStatus = CL_COMPLETE;
  fixture.Launch(Kernel(1), 300);
  auto lines = Lines(fixture.path);
  Check("its entry says why, and the objects are read again once the reads completed",
        lines.size() == 3 && Has(lines[0], "Key: 200,") &&
            Has(lines[0], "Object: O11, Skipped: MemoryLimit}") && Has(lines[1], "Key: 100,") &&
            Has(lines[1], "Size: 6") && Has(lines[2], "Key: 300,") &&
            Has(lines[2], "Hash: " + Hex({7})));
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
  Check("an object that cannot be allocated is skipped, and the others are read after it",
        lines.size() == 4 && Has(lines[0], "Object: O10, Skipped: OutOfHostMemory}") &&
            Has(lines[1], "Object: O11, Type: Buffer, Size: 2") && Has(lines[3], "Key: 200,") &&
            Has(lines[3], "Object: O11, Type: Buffer, Size: 2"));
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
  Check("the queue of reads after a launch that runs is not flushed", g_Flushes == 0);
  g_Events[g_LastMarker] = CL_COMPLETE;
  OtherCommand(*fixture.layer);
  OtherCommand(*fixture.layer);
  Check("the queue of reads after a launch that ended is flushed once",
        g_Flushes == 1 && g_FlushedQueues.count(Queue()) == 1 && Lines(fixture.path).empty());
  CompleteReads();
  OtherCommand(*fixture.layer);
  Check("the entries are written once the reads completed", Lines(fixture.path).size() == 1);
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
  Check("a command that the driver calls back for while the layer checks the reads returns, and "
        "the entries are written once",
        g_ReenteredLayer == nullptr && lines.size() == 1);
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
  Check("both launches are counted at the exit",
        fixture.layer->Drain(std::chrono::milliseconds(0)) == 2);
  Check("only the queue the application kept a reference to is flushed",
        g_FlushedQueues == std::set<cl_command_queue>{Queue(0)});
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
  Check("the release of an object without host memory neither flushes nor waits",
        g_Flushes == 0 && Lines(fixture.path).empty());
  CompleteReads();
  OtherCommand(*fixture.layer);

  fixture.Launch(Kernel(0), 200);
  g_Events[g_LastMarker] = CL_COMPLETE;
  g_QueriesUntilComplete = 3;
  ReleaseObject(fixture, 0, 10);
  auto lines = Lines(fixture.path);
  Check("the last release after the launch ended flushes and waits until the reads completed",
        g_Flushes == 1 && lines.size() == 2 && Has(lines[1], "Key: 200,") &&
            Has(lines[1], "Hash: " + Hex({1})));
  Check("and the layer released the object then", g_Objects[Mem(0)].References == 1);

  fixture.Launch(Kernel(0), 300);
  g_Objects[Mem(0)].References = 2;
  ReleaseObject(fixture, 0, 10);
  Check("the release of a reference that is not the last neither flushes nor waits",
        g_Flushes == 1 && Lines(fixture.path).size() == 2);
  g_Objects[Mem(0)].References = 1;
  CompleteReads();
  OtherCommand(*fixture.layer);

  // The launch waits for a user event that the application completes after the release.
  g_LaunchStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 400);
  cl_event launchEnd = g_LastMarker;
  ReleaseObject(fixture, 0, 10);
  Check("the last release before the launch ended returns at once, and the layer holds the object",
        g_Flushes == 1 && Lines(fixture.path).size() == 3 && g_Objects[Mem(0)].References == 2);
  g_Events[launchEnd] = CL_COMPLETE;
  OtherCommand(*fixture.layer);
  Check("a command after which the application does not know that commands ended does not wait",
        Lines(fixture.path).size() == 3);
  g_QueriesUntilComplete = 2;
  clFinishCommand finish(1, Queue());
  finish.m_Return.Value = CL_SUCCESS;
  layer.Post(finish);
  lines = Lines(fixture.path);
  Check("after clFinish the layer waits for the reads, and the entry has the contents",
        lines.size() == 4 && Has(lines[3], "Key: 400,") && Has(lines[3], "Hash: " + Hex({1})) &&
            g_Objects[Mem(0)].References == 1);

  fixture.Launch(Kernel(0), 500);
  launchEnd = g_LastMarker;
  ReleaseObject(fixture, 0, 10);
  g_Events[launchEnd] = CL_COMPLETE;
  const uint8_t byte = 0;
  clEnqueueWriteBufferCommand write(1, Queue(), Mem(0), CL_FALSE, 0, 1, &byte, 0, nullptr);
  write.m_Return.Value = CL_SUCCESS;
  layer.Post(write);
  Check("a write that does not block does not wait", Lines(fixture.path).size() == 4);
  write.m_blocking_write.Value = CL_TRUE;
  g_QueriesUntilComplete = 2;
  layer.Post(write);
  Check("a blocking write waits", Lines(fixture.path).size() == 5);
  fixture.Launch(Kernel(0), 600);
  launchEnd = g_LastMarker;
  ReleaseObject(fixture, 0, 10);
  g_Events[launchEnd] = CL_COMPLETE;
  uint8_t readByte = 0;
  clEnqueueReadBufferCommand read(1, Queue(), Mem(0), CL_TRUE, 0, 1, &readByte, 0, nullptr);
  read.m_Return.Value = CL_SUCCESS;
  g_QueriesUntilComplete = 2;
  layer.Post(read);
  Check("a blocking read waits", Lines(fixture.path).size() == 6);
  fixture.Launch(Kernel(0), 700);
  launchEnd = g_LastMarker;
  ReleaseObject(fixture, 0, 10);
  g_Events[launchEnd] = CL_COMPLETE;
  uint8_t usm[2] = {};
  clEnqueueMemcpyINTELCommand copy(1, Queue(), CL_FALSE, &usm[0], &usm[1], 1, 0, nullptr);
  copy.m_Return.Value = CL_SUCCESS;
  layer.Post(copy);
  Check("a copy of unified shared memory that does not block does not wait",
        Lines(fixture.path).size() == 6);
  copy.m_blocking.Value = CL_TRUE;
  g_QueriesUntilComplete = 2;
  layer.Post(copy);
  Check("a blocking copy of unified shared memory waits", Lines(fixture.path).size() == 7);
  fixture.Launch(Kernel(0), 800);
  launchEnd = g_LastMarker;
  ReleaseObject(fixture, 0, 10);
  g_Events[launchEnd] = CL_COMPLETE;
  clMemBlockingFreeINTELCommand blockingFree(1, nullptr, &usm[0]);
  blockingFree.m_Return.Value = CL_INVALID_VALUE;
  layer.Post(blockingFree);
  Check("a blocking free that failed does not wait", Lines(fixture.path).size() == 7);
  blockingFree.m_Return.Value = CL_SUCCESS;
  g_QueriesUntilComplete = 2;
  layer.Post(blockingFree);
  Check("a blocking free waits", Lines(fixture.path).size() == 8);
  Check("nothing is left", fixture.layer->Drain(std::chrono::milliseconds(0)) == 0 &&
                               g_Events.empty() && g_Objects[Mem(0)].References == 1);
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
  Check("the layer holds the events that the application sets callbacks for",
        g_EventReferences[ran] == 1 && g_EventReferences[gate] == 1);

  g_NewReadStatus = CL_QUEUED;
  g_LaunchStatus = CL_QUEUED;
  fixture.Launch(Kernel(0), 100);
  std::string error = ReleaseObject(fixture, 0, 10);
  Check("the release before the launch ended stops while an event callback may still run",
        Has(error, "event callback") && Has(error, "(launches 1)"));
  Check("and the layer released the event whose callback ran",
        g_EventReferences[ran] == 0 && g_EventReferences[gate] == 1);
  CompleteReads();
  OtherCommand(*fixture.layer);

  g_ApplicationStatus[gate] = CL_COMPLETE;
  fixture.Launch(Kernel(0), 200);
  error = ReleaseObject(fixture, 0, 10);
  Check("once the callbacks ran, the release does not stop",
        error.empty() && ApplicationEventsReleased());
  error = SetCallback(fixture, ApplicationEvent(2));
  Check("a callback set while the reads of a released object wait for a launch stops",
        Has(error, "sets an event callback") && Has(error, "launches 2:"));
  CompleteReads();
  OtherCommand(*fixture.layer);
  Check("a callback set once the reads completed does not stop",
        SetCallback(fixture, ApplicationEvent(3)).empty());

  fixture.Launch(Kernel(0), 300);
  g_DuringQuery = [&]() { error = ReleaseObject(fixture, 0, 10); };
  OtherCommand(*fixture.layer);
  Check("a release in a callback that the driver runs while the layer checks the reads stops",
        Has(error, "in a callback that the driver runs"));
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
  Check("the player, which keeps the memory, holds the object and does not wait",
        g_Flushes == 0 && Lines(fixture.path).empty() && g_Objects[Mem(0)].References == 2);
  CompleteReads();
  OtherCommand(*fixture.layer);
  const auto lines = Lines(fixture.path);
  Check("and the entry has the contents once the reads completed",
        lines.size() == 1 && Has(lines[0], "Hash: " + Hex({1})) &&
            g_Objects[Mem(0)].References == 1);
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
  Check("a queue whose properties cannot be queried is not read, and the entries have the error",
        g_Enqueued.empty() && lines.size() == 1 &&
            Has(lines[0], "Object: O10, Error: " + std::to_string(CL_INVALID_COMMAND_QUEUE) + "}"));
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
  Check("the exit counts a launch made while it checks the reads",
        fixture.layer->Drain(std::chrono::milliseconds(0)) == 2);
  const auto lines = Lines(fixture.path);
  Check("and writes the entries only of the launches it checked",
        lines.size() == 1 && Has(lines[0], "Key: 100,"));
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
  Check("an object created read only is left out", lines.size() == 1 && Has(lines[0], "O10"));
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
  Check("a cloned kernel has the arguments of its source", Lines(fixture.path).size() == 2);

  fixture.SetValue(Kernel(1), 1);
  fixture.Launch(Kernel(1), 8);
  Check("a value takes the place of an object argument", Lines(fixture.path).size() == 3);
  fixture.Launch(Kernel(0), 9);
  Check("the source kernel keeps its arguments", Lines(fixture.path).size() == 5);

  clSetKernelArgSVMPointerCommand svm(1, Kernel(0), 1, nullptr);
  svm.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(svm);
  fixture.Launch(Kernel(0), 12);
  Check("shared virtual memory takes the place of an object argument",
        Lines(fixture.path).size() == 6);
  fixture.SetObject(Kernel(0), 1, Mem(1), 11);
  clSetKernelArgMemPointerINTELCommand usm(1, Kernel(0), 1, nullptr);
  usm.m_Return.Value = CL_SUCCESS;
  fixture.layer->Post(usm);
  fixture.Launch(Kernel(0), 13);
  Check("unified shared memory takes the place of an object argument",
        Lines(fixture.path).size() == 7);
  fixture.SetObject(Kernel(0), 1, Mem(1), 11);

  clCreateKernelCommand created(1, nullptr, "add");
  created.m_Return.Value = Kernel(1);
  fixture.layer->Post(created);
  fixture.Launch(Kernel(1), 10);
  Check("a new kernel at the address of an old one has no arguments",
        Lines(fixture.path).size() == 7);

  g_Objects.erase(Mem(0));
  fixture.Launch(Kernel(0), 11);
  const auto lines = Lines(fixture.path);
  Check("an object the driver cannot read is an entry with the error",
        lines.size() == 9 && Has(lines[7], "Error: " + std::to_string(CL_INVALID_MEM_OBJECT)) &&
            !Has(lines[7], "Hash"));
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
  Check("an image is read as the pixels it has", lines.size() == 1 &&
                                                     Has(lines[0], "Type: Image2D, Size: 16") &&
                                                     Has(lines[0], "Hash: " + Hex(image.Bytes)));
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
    Check("the recorder reads the memory of the application",
          lines.size() == 1 &&
              Has(lines[0], "Kind: Read, Key: 40, Command: clEnqueueReadBuffer, "
                            "Object: O12, Offset: 2, Size: 4") &&
              Has(lines[0], "Hash: " + Hex(bytes)));

    clEnqueueReadBufferCommand nonBlocking(1, Queue(), Mem(0), CL_FALSE, 0, 4,
                                           const_cast<uint8_t*>(bytes.data()), 0, nullptr);
    nonBlocking.m_ptr.InHostMemory = true;
    nonBlocking.m_Return.Value = CL_SUCCESS;
    fixture.layer->Post(nonBlocking);
    clEnqueueReadBufferCommand failed(1, Queue(), Mem(0), CL_TRUE, 0, 4,
                                      const_cast<uint8_t*>(bytes.data()), 0, nullptr);
    failed.m_ptr.InHostMemory = true;
    failed.m_Return.Value = CL_INVALID_VALUE;
    fixture.layer->Post(failed);
    Check("a read that does not block or failed is not recorded", Lines(fixture.path).size() == 1);

    clEnqueueReadBufferCommand intoAllocation(1, Queue(), Mem(0), CL_TRUE, 0, 4,
                                              const_cast<uint8_t*>(bytes.data()), 0, nullptr);
    intoAllocation.m_Return.Value = CL_SUCCESS;
    fixture.layer->Post(intoAllocation);
    Check("a read into an allocation the stream holds by address is not recorded",
          Lines(fixture.path).size() == 1);
  }

  {
    Fixture fixture("reads_player.yml", config, true);
    clEnqueueReadBufferCommand read(1, Queue(), Mem(0), CL_TRUE, 0, 4, nullptr, 0, nullptr);
    read.m_ptr.Value = 0x1234;
    read.m_ptr.InHostMemory = true;
    read.m_Key = 41;
    read.m_Return.Value = CL_SUCCESS;
    fixture.layer->Post(read);
    Check("the player has no memory when it does not execute", Lines(fixture.path).empty());
    read.m_HostMemory = bytes.data();
    read.m_HostMemorySize = bytes.size();
    fixture.layer->Post(read);
    const auto lines = Lines(fixture.path);
    Check("the player reads the memory of the replayed command",
          lines.size() == 1 && Has(lines[0], "Hash: " + Hex(bytes)));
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
    Check("a rectangle is hashed by its rows", lines.size() == 2 && Has(lines[0], "Size: 4") &&
                                                   Has(lines[0], "Hash: " + Hex({1, 2, 3, 4})));
    Check("the padding around a rectangle is not part of the hash",
          lines.size() == 2 && Has(lines[1], "Hash: " + Hex({1, 2, 3, 4})));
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
  Check("the bytes are written to a file", content == std::string("\x01\x02\x03", 3));
}

} // namespace
} // namespace gits::opencl

int main() {
  gits::opencl::TestKernelSelection();
  gits::opencl::TestLaunchNumbers();
  gits::opencl::TestLaunchWaitingForApplication();
  gits::opencl::TestReadsThatDoNotComplete();
  gits::opencl::TestOutOfOrderQueue();
  gits::opencl::TestInOrderQueueWithEvent();
  gits::opencl::TestMarkerThatFails();
  gits::opencl::TestNothingToRead();
  gits::opencl::TestQueuesAreIndependent();
  gits::opencl::TestExit();
  gits::opencl::TestMemoryLimit();
  gits::opencl::TestObjectThatCannotBeAllocated();
  gits::opencl::TestReadsFlushedOnceLaunchEnded();
  gits::opencl::TestCommandDuringQuery();
  gits::opencl::TestQueueRelease();
  gits::opencl::TestHostMemoryRelease();
  gits::opencl::TestHostMemoryReleaseAndCallbacks();
  gits::opencl::TestHostMemoryReleaseInPlayer();
  gits::opencl::TestQueueThatCannotBeQueried();
  gits::opencl::TestLaunchDuringExit();
  gits::opencl::TestOmitReadOnly();
  gits::opencl::TestArgumentsOfKernels();
  gits::opencl::TestImageArgument();
  gits::opencl::TestReads();
  gits::opencl::TestRawData();
  if (gits::opencl::g_Failures != 0) {
    std::cout << gits::opencl::g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All dump layer tests passed" << std::endl;
  return 0;
}
