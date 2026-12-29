// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandsAuto.h"
#include "stateTracker.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <vector>

// Tests which commands the state restore of a subcapture writes again, from commands made up
// with the keys a stream would give them.

namespace gits::opencl {

namespace {

constexpr GITSKey PLATFORM = 1;
constexpr GITSKey DEVICE = 2;
constexpr GITSKey CONTEXT = 3;
constexpr GITSKey QUEUE = 4;

// Gives each command the next key and bytes that name it.
class Stream {
public:
  StateTracker Tracker;

  template <typename T>
  T& Add(T& command) {
    command.m_Key = ++m_Key;
    const char bytes[] = {static_cast<char>(m_Key)};
    Tracker.Track(command, bytes, sizeof(bytes));
    return command;
  }

  // The keys of the commands the state restore writes again.
  std::vector<GITSKey> Written() const {
    std::vector<GITSKey> keys;
    for (const auto& command : Tracker.Plan().Commands) {
      keys.push_back(command->Key);
    }
    return keys;
  }

  // The keys of the commands so far: the next has the key after them.
  GITSKey Key() const {
    return m_Key;
  }

  // Creates the platform, its device, a context and a queue, with the commands 1 to 4.
  void Start() {
    clGetPlatformIDsCommand platforms;
    platforms.m_platforms.Key = {PLATFORM};
    Add(platforms);
    clGetDeviceIDsCommand devices;
    devices.m_platform.Key = PLATFORM;
    devices.m_devices.Key = {DEVICE};
    Add(devices);
    clCreateContextCommand context;
    context.m_devices.Key = {DEVICE};
    context.m_Return.Key = CONTEXT;
    Add(context);
    clCreateCommandQueueWithPropertiesCommand queue;
    queue.m_context.Key = CONTEXT;
    queue.m_device.Key = DEVICE;
    queue.m_Return.Key = QUEUE;
    Add(queue);
  }

  GITSKey Buffer() {
    clCreateBufferCommand buffer;
    buffer.m_context.Key = CONTEXT;
    buffer.m_Return.Key = 100 + m_Key;
    return Add(buffer).m_Return.Key;
  }

  void ReleaseBuffer(GITSKey key) {
    clReleaseMemObjectCommand release;
    release.m_memobj.Key = key;
    Add(release);
  }

  GITSKey Program() {
    clCreateProgramWithSourceCommand program;
    program.m_context.Key = CONTEXT;
    program.m_Return.Key = 100 + m_Key;
    Add(program);
    clBuildProgramCommand build;
    build.m_program.Key = program.m_Return.Key;
    Add(build);
    return program.m_Return.Key;
  }

  GITSKey Kernel(GITSKey program) {
    clCreateKernelCommand kernel;
    kernel.m_program.Key = program;
    kernel.m_Return.Key = 100 + m_Key;
    return Add(kernel).m_Return.Key;
  }

  void SetArgument(GITSKey kernel, cl_uint index, GITSKey buffer) {
    clSetKernelArgCommand argument;
    argument.m_kernel.Key = kernel;
    argument.m_arg_index.Value = index;
    argument.m_arg_value.HasValue = true;
    if (buffer != 0) {
      argument.m_arg_value.ContentType = KernelArgValueArgument::Content::MemObject;
      argument.m_arg_value.Key = buffer;
    }
    Add(argument);
  }

  GITSKey Launch(GITSKey kernel, std::vector<GITSKey> waits = {}) {
    clEnqueueNDRangeKernelCommand launch;
    launch.m_command_queue.Key = QUEUE;
    launch.m_kernel.Key = kernel;
    launch.m_event_wait_list.Key = std::move(waits);
    launch.m_event.Key = {100 + m_Key};
    return Add(launch).m_event.Key[0];
  }

private:
  GITSKey m_Key{};
};

TEST_CASE("OpenCL state tracker: start", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  UNSCOPED_INFO("the platform, the device, the context and the queue are written again");
  CHECK(stream.Written() == std::vector<GITSKey>({1, 2, 3, 4}));
  const auto plan = stream.Tracker.Plan();
  UNSCOPED_INFO("the context and the queue are live");
  CHECK(plan.Live == std::vector<GITSKey>({CONTEXT, QUEUE}));
  UNSCOPED_INFO("a queue knows its context");
  CHECK(stream.Tracker.Find(QUEUE)->Context == CONTEXT);
}

TEST_CASE("OpenCL state tracker: GL context devices", "[OpenCL][stateTracker]") {
  Stream stream;
  clGetPlatformIDsCommand platforms;
  platforms.m_platforms.Key = {PLATFORM};
  stream.Add(platforms);
  clGetGLContextInfoKHRCommand devices;
  devices.m_properties.PlatformKey = PLATFORM;
  devices.m_param_name.Value = CL_CURRENT_DEVICE_FOR_GL_CONTEXT_KHR;
  stream.Add(devices);
  clCreateContextCommand context;
  context.m_devices.Key = {DEVICE};
  context.m_Return.Key = CONTEXT;
  stream.Add(context);
  UNSCOPED_INFO("the query of the device of an OpenGL context is written again");
  CHECK(stream.Written() == std::vector<GITSKey>({1, 2, 3}));
}

TEST_CASE("OpenCL state tracker: released objects", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  const GITSKey kept = stream.Buffer();
  const GITSKey released = stream.Buffer();
  stream.ReleaseBuffer(released);
  UNSCOPED_INFO("a released buffer is not written again");
  CHECK(stream.Written() == std::vector<GITSKey>({1, 2, 3, 4, 5}));
  UNSCOPED_INFO("a live buffer knows its context");
  CHECK(stream.Tracker.Find(kept)->Context == CONTEXT);

  clRetainMemObjectCommand retain;
  retain.m_memobj.Key = kept;
  stream.Add(retain);
  stream.ReleaseBuffer(kept);
  UNSCOPED_INFO("a retained buffer stays after a release");
  CHECK(stream.Tracker.Find(kept)->References == 1);
  stream.ReleaseBuffer(kept);
  UNSCOPED_INFO("a buffer released as often as it was referenced is not live");
  CHECK(!stream.Tracker.Find(kept)->IsLive());
  stream.ReleaseBuffer(kept);
  UNSCOPED_INFO("a release more than the references does nothing");
  CHECK(stream.Tracker.Find(kept)->References == 0);
}

TEST_CASE("OpenCL state tracker: kernel arguments", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  const GITSKey program = stream.Program(); // 5, 6
  const GITSKey kernel = stream.Kernel(program);
  const GITSKey first = stream.Buffer();  // 8
  const GITSKey second = stream.Buffer(); // 9
  stream.SetArgument(kernel, 0, first);   // 10
  stream.SetArgument(kernel, 1, 0);       // 11
  stream.SetArgument(kernel, 0, second);  // 12
  stream.ReleaseBuffer(first);
  stream.ReleaseBuffer(second); // 14

  clReleaseProgramCommand releaseProgram;
  releaseProgram.m_program.Key = program;
  stream.Add(releaseProgram);
  UNSCOPED_INFO("a kernel keeps its program, its build, the last argument at each index and the "
                "buffers its arguments take");
  CHECK(stream.Written() == std::vector<GITSKey>({1, 2, 3, 4, 5, 6, 7, 9, 11, 12}));
  const auto plan = stream.Tracker.Plan();
  UNSCOPED_INFO("the released objects a kernel needs are released after the state restore");
  CHECK(plan.Released == std::vector<GITSKey>({program, second}));

  const GITSKey event = stream.Launch(kernel);
  UNSCOPED_INFO("a launch is not written again");
  CHECK(stream.Written().size() == 10);
  UNSCOPED_INFO("the event of a launch knows its queue");
  CHECK((stream.Tracker.Find(event)->Queue == QUEUE && stream.Tracker.Find(event)->IsLive()));

  clReleaseKernelCommand releaseKernel;
  releaseKernel.m_kernel.Key = kernel;
  stream.Add(releaseKernel);
  clReleaseEventCommand releaseEvent;
  releaseEvent.m_event.Key = event;
  stream.Add(releaseEvent);
  UNSCOPED_INFO("objects nothing live needs are not written again");
  CHECK(stream.Written() == std::vector<GITSKey>({1, 2, 3, 4}));
}

TEST_CASE("OpenCL state tracker: clone", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  const GITSKey kernel = stream.Kernel(stream.Program()); // 5, 6, 7
  const GITSKey first = stream.Buffer();                  // 8
  stream.SetArgument(kernel, 0, first);                   // 9
  clCloneKernelCommand clone;
  clone.m_source_kernel.Key = kernel;
  clone.m_Return.Key = 200;
  stream.Add(clone);                      // 10
  const GITSKey second = stream.Buffer(); // 11
  stream.SetArgument(kernel, 0, second);  // 12
  clReleaseKernelCommand release;
  release.m_kernel.Key = kernel;
  stream.Add(release);
  stream.ReleaseBuffer(first);
  stream.ReleaseBuffer(second);
  UNSCOPED_INFO("a clone keeps the arguments its kernel had when it was cloned");
  CHECK(stream.Written() == std::vector<GITSKey>({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}));
}

TEST_CASE("OpenCL state tracker: launched programs", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  const GITSKey launched = stream.Program();
  const GITSKey kernel = stream.Kernel(launched);
  const GITSKey later = stream.Program();
  const GITSKey laterKernel = stream.Kernel(later);
  clCloneKernelCommand clone;
  clone.m_source_kernel.Key = kernel;
  clone.m_Return.Key = 200;
  stream.Add(clone);
  clCloneKernelCommand cloneOfClone;
  cloneOfClone.m_source_kernel.Key = clone.m_Return.Key;
  cloneOfClone.m_Return.Key = 201;
  stream.Add(cloneOfClone);
  UNSCOPED_INFO("a kernel and its clones know their program");
  CHECK((stream.Tracker.ProgramOf(kernel) == launched &&
         stream.Tracker.ProgramOf(cloneOfClone.m_Return.Key) == launched &&
         stream.Tracker.ProgramOf(laterKernel) == later));
  UNSCOPED_INFO("a key of no kernel has no program");
  CHECK(stream.Tracker.ProgramOf(QUEUE) == 0);

  stream.Launch(cloneOfClone.m_Return.Key);
  clReleaseProgramCommand release;
  release.m_program.Key = launched;
  stream.Add(release);
  stream.Tracker.MarkRangeStart();
  stream.Launch(laterKernel);
  clEnqueueTaskCommand task;
  task.m_command_queue.Key = QUEUE;
  task.m_kernel.Key = kernel;
  UNSCOPED_INFO("a task enqueues its kernel");
  CHECK(StateTracker::EnqueuedKernel(task) == kernel);
  UNSCOPED_INFO("a released program, a clone of whose kernel ran before the range, ran before it");
  CHECK(stream.Tracker.Find(launched)->LaunchedBeforeRange);
  UNSCOPED_INFO("a program whose kernel runs only in the range did not launch before it");
  CHECK(!stream.Tracker.Find(later)->LaunchedBeforeRange);
}

TEST_CASE("OpenCL state tracker: sub buffer", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  const GITSKey buffer = stream.Buffer(); // 5
  clCreateSubBufferCommand sub;
  sub.m_buffer.Key = buffer;
  sub.m_Return.Key = 300;
  stream.Add(sub);
  stream.ReleaseBuffer(buffer);
  UNSCOPED_INFO("a sub-buffer keeps its buffer");
  CHECK(stream.Written() == std::vector<GITSKey>({1, 2, 3, 4, 5, 6}));
  UNSCOPED_INFO("a sub-buffer knows its buffer");
  CHECK(stream.Tracker.Find(300)->Parent == buffer);
}

TEST_CASE("OpenCL state tracker: user events", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  const GITSKey kernel = stream.Kernel(stream.Program());
  clCreateUserEventCommand user;
  user.m_context.Key = CONTEXT;
  user.m_Return.Key = 400;
  stream.Add(user);
  UNSCOPED_INFO("a user event without status that nothing waits for is created again");
  CHECK((stream.Written().back() == user.m_Key && stream.Tracker.PendingUserEvents().empty()));
  stream.Launch(kernel, {400});
  UNSCOPED_INFO("a launch that waits for a user event without status is pending");
  CHECK((stream.Tracker.PendingUserEvents() == std::vector<GITSKey>({400}) &&
         stream.Tracker.Find(400)->WaitedBy == stream.Key()));
  clSetUserEventStatusCommand status;
  status.m_event.Key = 400;
  status.m_execution_status.Value = CL_COMPLETE;
  stream.Add(status);
  UNSCOPED_INFO("a user event with a status is not pending");
  CHECK(stream.Tracker.PendingUserEvents().empty());
  UNSCOPED_INFO("a user event keeps its status");
  CHECK(stream.Written().back() == stream.Key());
}

TEST_CASE("OpenCL state tracker: failed commands", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  const GITSKey kernel = stream.Kernel(stream.Program()); // 5, 6, 7
  clSetKernelArgCommand argument;
  argument.m_kernel.Key = kernel;
  argument.m_Return.Value = CL_INVALID_ARG_SIZE;
  stream.Add(argument);
  UNSCOPED_INFO("a command that failed is not written again");
  CHECK(stream.Written().size() == 7);
}

TEST_CASE("OpenCL state tracker: maps", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  const GITSKey buffer = stream.Buffer();
  clEnqueueMapBufferCommand map;
  map.m_command_queue.Key = QUEUE;
  map.m_buffer.Key = buffer;
  map.m_Return.Value = 0x1000;
  stream.Add(map);
  map.m_Return.Value = 0x2000;
  stream.Add(map);
  const auto& maps = stream.Tracker.Find(buffer)->Maps;
  UNSCOPED_INFO("a mapped buffer keeps its regions with the addresses of the stream");
  CHECK((maps.size() == 2 && maps[0].Address == 0x1000 && maps[1].Address == 0x2000 &&
         maps[0].Map->GetId() == CommandId::ID_CLENQUEUEMAPBUFFER));
  clEnqueueUnmapMemObjectCommand unmap;
  unmap.m_command_queue.Key = QUEUE;
  unmap.m_memobj.Key = buffer;
  unmap.m_mapped_ptr.Value = 0x1000;
  stream.Add(unmap);
  UNSCOPED_INFO("an unmap ends the region of its address");
  CHECK((maps.size() == 1 && maps[0].Address == 0x2000));
  UNSCOPED_INFO("a mapped buffer is listed");
  CHECK(stream.Tracker.Mapped() == std::vector<GITSKey>({buffer}));
  unmap.m_mapped_ptr.Value = 0x2000;
  stream.Add(unmap);
  UNSCOPED_INFO("an unmapped buffer is not mapped");
  CHECK(stream.Tracker.Mapped().empty());
}

TEST_CASE("OpenCL state tracker: image of buffer", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  const GITSKey buffer = stream.Buffer();
  clCreateImageCommand image;
  image.m_context.Key = CONTEXT;
  image.m_image_desc.MemObjectKey = buffer;
  image.m_Return.Key = 700;
  stream.Add(image);
  UNSCOPED_INFO("an image made of a buffer has the buffer as its parent");
  CHECK((stream.Tracker.Find(700)->Parent == buffer && stream.Tracker.Find(700)->IsImage()));
}

TEST_CASE("OpenCL state tracker: contents owners", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  const GITSKey kernel = stream.Kernel(stream.Program());
  const GITSKey argument = stream.Buffer();
  stream.SetArgument(kernel, 0, argument);
  stream.ReleaseBuffer(argument);
  const GITSKey kept = stream.Buffer();
  const GITSKey parent = stream.Buffer();
  clCreateSubBufferCommand sub;
  sub.m_buffer.Key = parent;
  sub.m_Return.Key = 300;
  stream.Add(sub);
  sub.m_Return.Key = 301;
  stream.Add(sub);
  stream.ReleaseBuffer(parent);
  const GITSKey imageParent = stream.Buffer();
  clCreateImageCommand image;
  image.m_context.Key = CONTEXT;
  image.m_image_desc.MemObjectKey = imageParent;
  image.m_Return.Key = 700;
  stream.Add(image);
  stream.ReleaseBuffer(imageParent);
  const GITSKey liveParent = stream.Buffer();
  sub.m_buffer.Key = liveParent;
  sub.m_Return.Key = 302;
  stream.Add(sub);
  const auto plan = stream.Tracker.Plan();
  UNSCOPED_INFO("the released buffer of an argument is restored");
  CHECK(std::find(plan.Released.begin(), plan.Released.end(), argument) != plan.Released.end());
  UNSCOPED_INFO(
      "a released buffer gets no contents, a sub-buffer or an image of a released object gets "
      "its own, and one of a live object gets them with that object");
  CHECK(stream.Tracker.ContentsOwners() == std::vector<GITSKey>({kept, liveParent, 300, 301, 700}));
}

TEST_CASE("OpenCL state tracker: uses", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  const GITSKey kernel = stream.Kernel(stream.Program()); // 5, 6, 7
  const GITSKey buffer = stream.Buffer();                 // 8
  clCreateSubBufferCommand sub;
  sub.m_buffer.Key = buffer;
  sub.m_Return.Key = 300;
  stream.Add(sub);
  const GITSKey other = stream.Buffer();
  stream.SetArgument(kernel, 0, 300);
  stream.SetArgument(kernel, 1, other);

  clEnqueueNDRangeKernelCommand launch;
  launch.m_command_queue.Key = QUEUE;
  launch.m_kernel.Key = kernel;
  launch.m_event.Key = {500};
  UNSCOPED_INFO(
      "a launch uses its queue, its kernel, the objects of the arguments and the buffers of "
      "the sub-buffers among them");
  CHECK(stream.Tracker.Uses(launch) == std::vector<GITSKey>({QUEUE, kernel, buffer, other, 300}));
  stream.Add(launch);
  UNSCOPED_INFO("the event of a launch is in the context of its queue");
  CHECK(stream.Tracker.Find(500)->Context == CONTEXT);

  clSetKernelArgCommand argument;
  argument.m_kernel.Key = kernel;
  argument.m_arg_index.Value = 2;
  UNSCOPED_INFO("a command that is not an enqueue uses only what it takes");
  CHECK(stream.Tracker.Uses(argument) == std::vector<GITSKey>({kernel}));
}

TEST_CASE("OpenCL state tracker: range start", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  clCreatePipeCommand pipe;
  pipe.m_context.Key = CONTEXT;
  pipe.m_Return.Key = 600;
  stream.Add(pipe);
  stream.Tracker.MarkRangeStart();
  const GITSKey buffer = stream.Buffer();
  UNSCOPED_INFO("a pipe is a pipe");
  CHECK(stream.Tracker.Find(600)->IsPipe());
  UNSCOPED_INFO("an object created before the range start is marked");
  CHECK(stream.Tracker.Find(600)->BeforeRange);
  UNSCOPED_INFO("an object created after the range start is not marked");
  CHECK(!stream.Tracker.Find(buffer)->BeforeRange);
  UNSCOPED_INFO("a buffer is neither an image nor a pipe");
  CHECK((!stream.Tracker.Find(buffer)->IsImage() && !stream.Tracker.Find(buffer)->IsPipe()));
}

TEST_CASE("OpenCL state tracker: allocations", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  clSVMAllocCommand alloc;
  alloc.m_context.Key = CONTEXT;
  alloc.m_size.Value = 0x100;
  alloc.m_Return.Value = 0x1000;
  stream.Add(alloc);
  clDeviceMemAllocINTELCommand device;
  device.m_context.Key = CONTEXT;
  device.m_device.Key = DEVICE;
  device.m_size.Value = 0x100;
  device.m_Return.Value = 0x2000;
  stream.Add(device);
  const auto& allocations = stream.Tracker.Allocations();
  UNSCOPED_INFO("allocations are kept by their addresses");
  CHECK((allocations.size() == 2 && allocations.at(0x1000).Size == 0x100 &&
         allocations.at(0x2000).Context == CONTEXT));
  const std::vector<GITSKey> written = stream.Written();
  UNSCOPED_INFO("the allocations are written again");
  CHECK((std::find(written.begin(), written.end(), alloc.m_Key) != written.end() &&
         std::find(written.begin(), written.end(), device.m_Key) != written.end()));

  clEnqueueSVMMapCommand map;
  map.m_command_queue.Key = QUEUE;
  map.m_svm_ptr.Value = 0x1010;
  stream.Add(map);
  UNSCOPED_INFO("a map of a region in an allocation is kept");
  CHECK((allocations.at(0x1000).Maps.size() == 1 &&
         allocations.at(0x1000).Maps[0].Address == 0x1010));
  clEnqueueSVMUnmapCommand unmap;
  unmap.m_command_queue.Key = QUEUE;
  unmap.m_svm_ptr.Value = 0x1010;
  stream.Add(unmap);
  UNSCOPED_INFO("an unmapped region is forgotten");
  CHECK(allocations.at(0x1000).Maps.empty());

  clSVMFreeCommand free;
  free.m_context.Key = CONTEXT;
  free.m_svm_pointer.Value = 0x1000;
  stream.Add(free);
  clEnqueueSVMFreeCommand enqueuedFree;
  enqueuedFree.m_command_queue.Key = QUEUE;
  enqueuedFree.m_svm_pointers.Value = {0x2000};
  stream.Add(enqueuedFree);
  UNSCOPED_INFO("freed allocations are forgotten");
  CHECK(allocations.empty());
}

TEST_CASE("OpenCL state tracker: released context of allocation", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  clHostMemAllocINTELCommand host;
  host.m_context.Key = CONTEXT;
  host.m_size.Value = 0x100;
  host.m_Return.Value = 0x3000;
  stream.Add(host);
  clReleaseCommandQueueCommand queue;
  queue.m_command_queue.Key = QUEUE;
  stream.Add(queue);
  clReleaseContextCommand context;
  context.m_context.Key = CONTEXT;
  stream.Add(context);
  const StateTracker::RestorePlan plan = stream.Tracker.Plan();
  UNSCOPED_INFO("the context of an allocation that was not freed is restored");
  CHECK(std::find(plan.Released.begin(), plan.Released.end(), CONTEXT) != plan.Released.end());
}

TEST_CASE("OpenCL state tracker: semaphores", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  clCreateSemaphoreWithPropertiesKHRCommand exported;
  exported.m_context.Key = CONTEXT;
  exported.m_Return.Key = 500;
  stream.Add(exported);
  clGetSemaphoreHandleForTypeKHRCommand handle;
  handle.m_sema_object.Key = 500;
  handle.m_device.Key = DEVICE;
  handle.m_handle_type.Value = CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR;
  stream.Add(handle);
  clCreateSemaphoreWithPropertiesKHRCommand imported;
  imported.m_context.Key = CONTEXT;
  imported.m_sema_props.HasValue = true;
  imported.m_sema_props.ExportKeys = {handle.m_Key};
  imported.m_Return.Key = 501;
  stream.Add(imported);
  UNSCOPED_INFO("an export of a semaphore is written again with the semaphore");
  CHECK(stream.Written() == std::vector<GITSKey>({1, 2, 3, 4, 5, 6, 7}));
  UNSCOPED_INFO("an imported payload is held by the semaphore that exported it");
  CHECK((stream.Tracker.PayloadOwner(501) == 500 && stream.Tracker.PayloadOwner(500) == 500));

  clEnqueueSignalSemaphoresKHRCommand signal;
  signal.m_command_queue.Key = QUEUE;
  signal.m_sema_objects.Key = {501};
  stream.Add(signal);
  UNSCOPED_INFO("a signal of an import signals the payload of the export");
  CHECK((stream.Tracker.Find(500)->Signaled && !stream.Tracker.Find(501)->Signaled &&
         stream.Tracker.Find(500)->Queue == QUEUE));
  clEnqueueWaitSemaphoresKHRCommand wait;
  wait.m_command_queue.Key = QUEUE;
  wait.m_sema_objects.Key = {500};
  stream.Add(wait);
  UNSCOPED_INFO("a wait unsignals the payload");
  CHECK(!stream.Tracker.Find(500)->Signaled);

  clReleaseSemaphoreKHRCommand release;
  release.m_sema_object.Key = 500;
  stream.Add(release);
  const StateTracker::RestorePlan plan = stream.Tracker.Plan();
  UNSCOPED_INFO("the exporting semaphore of a live import is restored");
  CHECK((plan.Released == std::vector<GITSKey>({500}) &&
         std::find(plan.Live.begin(), plan.Live.end(), 501) != plan.Live.end()));
}

TEST_CASE("OpenCL state tracker: imported memory", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  clCreateBufferWithPropertiesINTELCommand buffer;
  buffer.m_context.Key = CONTEXT;
  buffer.m_properties.HasValue = true;
  buffer.m_properties.ExportKeys = {0, 70};
  buffer.m_Return.Key = 600;
  stream.Add(buffer);
  clCreateImageWithPropertiesINTELCommand image;
  image.m_context.Key = CONTEXT;
  image.m_properties.HasValue = true;
  image.m_properties.ExportKeys = {71};
  image.m_Return.Key = 601;
  stream.Add(image);
  UNSCOPED_INFO("the Intel memory commands import the export they name");
  CHECK((stream.Tracker.Find(600)->ImportedExport == 70 &&
         stream.Tracker.Find(601)->ImportedExport == 71));
}

TEST_CASE("OpenCL state tracker: compaction", "[OpenCL][stateTracker]") {
  Stream stream;
  stream.Start();
  const GITSKey kernel = stream.Kernel(stream.Program());
  const GITSKey needed = stream.Buffer();
  stream.SetArgument(kernel, 0, needed);
  stream.ReleaseBuffer(needed);
  for (int i = 0; i < 3000; ++i) {
    stream.ReleaseBuffer(stream.Buffer());
  }
  UNSCOPED_INFO("released objects nothing needs are forgotten");
  CHECK(stream.Tracker.ReleasedCount() < 2000);
  UNSCOPED_INFO("a released object a live one needs stays");
  CHECK(stream.Tracker.Find(needed) != nullptr);
}

} // namespace

} // namespace gits::opencl
