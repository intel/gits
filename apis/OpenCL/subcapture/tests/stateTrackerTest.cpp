// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandsAuto.h"
#include "stateTracker.h"

#include <algorithm>
#include <iostream>
#include <vector>

// Tests which commands the state restore of a subcapture writes again, from commands made up
// with the keys a stream would give them.

namespace gits::opencl {

namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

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

void TestStart() {
  Stream stream;
  stream.Start();
  Check("the platform, the device, the context and the queue are written again",
        stream.Written() == std::vector<GITSKey>({1, 2, 3, 4}));
  const auto plan = stream.Tracker.Plan();
  Check("the context and the queue are live", plan.Live == std::vector<GITSKey>({CONTEXT, QUEUE}));
  Check("a queue knows its context", stream.Tracker.Find(QUEUE)->Context == CONTEXT);
}

void TestGlContextDevices() {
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
  Check("the query of the device of an OpenGL context is written again",
        stream.Written() == std::vector<GITSKey>({1, 2, 3}));
}

void TestReleasedObjects() {
  Stream stream;
  stream.Start();
  const GITSKey kept = stream.Buffer();
  const GITSKey released = stream.Buffer();
  stream.ReleaseBuffer(released);
  Check("a released buffer is not written again",
        stream.Written() == std::vector<GITSKey>({1, 2, 3, 4, 5}));
  Check("a live buffer knows its context", stream.Tracker.Find(kept)->Context == CONTEXT);

  clRetainMemObjectCommand retain;
  retain.m_memobj.Key = kept;
  stream.Add(retain);
  stream.ReleaseBuffer(kept);
  Check("a retained buffer stays after a release", stream.Tracker.Find(kept)->References == 1);
  stream.ReleaseBuffer(kept);
  Check("a buffer released as often as it was referenced is not live",
        !stream.Tracker.Find(kept)->IsLive());
  stream.ReleaseBuffer(kept);
  Check("a release more than the references does nothing",
        stream.Tracker.Find(kept)->References == 0);
}

void TestKernelArguments() {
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
  Check("a kernel keeps its program, its build, the last argument at each index and the "
        "buffers its arguments take",
        stream.Written() == std::vector<GITSKey>({1, 2, 3, 4, 5, 6, 7, 9, 11, 12}));
  const auto plan = stream.Tracker.Plan();
  Check("the released objects a kernel needs are released after the state restore",
        plan.Released == std::vector<GITSKey>({program, second}));

  const GITSKey event = stream.Launch(kernel);
  Check("a launch is not written again", stream.Written().size() == 10);
  Check("the event of a launch knows its queue",
        stream.Tracker.Find(event)->Queue == QUEUE && stream.Tracker.Find(event)->IsLive());

  clReleaseKernelCommand releaseKernel;
  releaseKernel.m_kernel.Key = kernel;
  stream.Add(releaseKernel);
  clReleaseEventCommand releaseEvent;
  releaseEvent.m_event.Key = event;
  stream.Add(releaseEvent);
  Check("objects nothing live needs are not written again",
        stream.Written() == std::vector<GITSKey>({1, 2, 3, 4}));
}

void TestClone() {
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
  Check("a clone keeps the arguments its kernel had when it was cloned",
        stream.Written() == std::vector<GITSKey>({1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12}));
}

void TestLaunchedPrograms() {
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
  Check("a kernel and its clones know their program",
        stream.Tracker.ProgramOf(kernel) == launched &&
            stream.Tracker.ProgramOf(cloneOfClone.m_Return.Key) == launched &&
            stream.Tracker.ProgramOf(laterKernel) == later);
  Check("a key of no kernel has no program", stream.Tracker.ProgramOf(QUEUE) == 0);

  stream.Launch(cloneOfClone.m_Return.Key);
  clReleaseProgramCommand release;
  release.m_program.Key = launched;
  stream.Add(release);
  stream.Tracker.MarkRangeStart();
  stream.Launch(laterKernel);
  clEnqueueTaskCommand task;
  task.m_command_queue.Key = QUEUE;
  task.m_kernel.Key = kernel;
  Check("a task enqueues its kernel", StateTracker::EnqueuedKernel(task) == kernel);
  Check("a released program, a clone of whose kernel ran before the range, ran before it",
        stream.Tracker.Find(launched)->LaunchedBeforeRange);
  Check("a program whose kernel runs only in the range did not launch before it",
        !stream.Tracker.Find(later)->LaunchedBeforeRange);
}

void TestSubBuffer() {
  Stream stream;
  stream.Start();
  const GITSKey buffer = stream.Buffer(); // 5
  clCreateSubBufferCommand sub;
  sub.m_buffer.Key = buffer;
  sub.m_Return.Key = 300;
  stream.Add(sub);
  stream.ReleaseBuffer(buffer);
  Check("a sub-buffer keeps its buffer",
        stream.Written() == std::vector<GITSKey>({1, 2, 3, 4, 5, 6}));
  Check("a sub-buffer knows its buffer", stream.Tracker.Find(300)->Parent == buffer);
}

void TestUserEvents() {
  Stream stream;
  stream.Start();
  const GITSKey kernel = stream.Kernel(stream.Program());
  clCreateUserEventCommand user;
  user.m_context.Key = CONTEXT;
  user.m_Return.Key = 400;
  stream.Add(user);
  Check("a user event without status that nothing waits for is created again",
        stream.Written().back() == user.m_Key && stream.Tracker.PendingUserEvents().empty());
  stream.Launch(kernel, {400});
  Check("a launch that waits for a user event without status is pending",
        stream.Tracker.PendingUserEvents() == std::vector<GITSKey>({400}) &&
            stream.Tracker.Find(400)->WaitedBy == stream.Key());
  clSetUserEventStatusCommand status;
  status.m_event.Key = 400;
  status.m_execution_status.Value = CL_COMPLETE;
  stream.Add(status);
  Check("a user event with a status is not pending", stream.Tracker.PendingUserEvents().empty());
  Check("a user event keeps its status", stream.Written().back() == stream.Key());
}

void TestFailedCommands() {
  Stream stream;
  stream.Start();
  const GITSKey kernel = stream.Kernel(stream.Program()); // 5, 6, 7
  clSetKernelArgCommand argument;
  argument.m_kernel.Key = kernel;
  argument.m_Return.Value = CL_INVALID_ARG_SIZE;
  stream.Add(argument);
  Check("a command that failed is not written again", stream.Written().size() == 7);
}

void TestMaps() {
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
  Check("a mapped buffer keeps its regions with the addresses of the stream",
        maps.size() == 2 && maps[0].Address == 0x1000 && maps[1].Address == 0x2000 &&
            maps[0].Map->GetId() == CommandId::ID_CLENQUEUEMAPBUFFER);
  clEnqueueUnmapMemObjectCommand unmap;
  unmap.m_command_queue.Key = QUEUE;
  unmap.m_memobj.Key = buffer;
  unmap.m_mapped_ptr.Value = 0x1000;
  stream.Add(unmap);
  Check("an unmap ends the region of its address", maps.size() == 1 && maps[0].Address == 0x2000);
  Check("a mapped buffer is listed", stream.Tracker.Mapped() == std::vector<GITSKey>({buffer}));
  unmap.m_mapped_ptr.Value = 0x2000;
  stream.Add(unmap);
  Check("an unmapped buffer is not mapped", stream.Tracker.Mapped().empty());
}

void TestImageOfBuffer() {
  Stream stream;
  stream.Start();
  const GITSKey buffer = stream.Buffer();
  clCreateImageCommand image;
  image.m_context.Key = CONTEXT;
  image.m_image_desc.MemObjectKey = buffer;
  image.m_Return.Key = 700;
  stream.Add(image);
  Check("an image made of a buffer has the buffer as its parent",
        stream.Tracker.Find(700)->Parent == buffer && stream.Tracker.Find(700)->IsImage());
}

void TestContentsOwners() {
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
  Check("the released buffer of an argument is restored",
        std::find(plan.Released.begin(), plan.Released.end(), argument) != plan.Released.end());
  Check("a released buffer gets no contents, a sub-buffer or an image of a released object gets "
        "its own, and one of a live object gets them with that object",
        stream.Tracker.ContentsOwners() == std::vector<GITSKey>({kept, liveParent, 300, 301, 700}));
}

void TestUses() {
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
  Check("a launch uses its queue, its kernel, the objects of the arguments and the buffers of "
        "the sub-buffers among them",
        stream.Tracker.Uses(launch) == std::vector<GITSKey>({QUEUE, kernel, buffer, other, 300}));
  stream.Add(launch);
  Check("the event of a launch is in the context of its queue",
        stream.Tracker.Find(500)->Context == CONTEXT);

  clSetKernelArgCommand argument;
  argument.m_kernel.Key = kernel;
  argument.m_arg_index.Value = 2;
  Check("a command that is not an enqueue uses only what it takes",
        stream.Tracker.Uses(argument) == std::vector<GITSKey>({kernel}));
}

void TestRangeStart() {
  Stream stream;
  stream.Start();
  clCreatePipeCommand pipe;
  pipe.m_context.Key = CONTEXT;
  pipe.m_Return.Key = 600;
  stream.Add(pipe);
  stream.Tracker.MarkRangeStart();
  const GITSKey buffer = stream.Buffer();
  Check("a pipe is a pipe", stream.Tracker.Find(600)->IsPipe());
  Check("an object created before the range start is marked",
        stream.Tracker.Find(600)->BeforeRange);
  Check("an object created after the range start is not marked",
        !stream.Tracker.Find(buffer)->BeforeRange);
  Check("a buffer is neither an image nor a pipe",
        !stream.Tracker.Find(buffer)->IsImage() && !stream.Tracker.Find(buffer)->IsPipe());
}

void TestAllocations() {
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
  Check("allocations are kept by their addresses", allocations.size() == 2 &&
                                                       allocations.at(0x1000).Size == 0x100 &&
                                                       allocations.at(0x2000).Context == CONTEXT);
  const std::vector<GITSKey> written = stream.Written();
  Check("the allocations are written again",
        std::find(written.begin(), written.end(), alloc.m_Key) != written.end() &&
            std::find(written.begin(), written.end(), device.m_Key) != written.end());

  clEnqueueSVMMapCommand map;
  map.m_command_queue.Key = QUEUE;
  map.m_svm_ptr.Value = 0x1010;
  stream.Add(map);
  Check("a map of a region in an allocation is kept",
        allocations.at(0x1000).Maps.size() == 1 &&
            allocations.at(0x1000).Maps[0].Address == 0x1010);
  clEnqueueSVMUnmapCommand unmap;
  unmap.m_command_queue.Key = QUEUE;
  unmap.m_svm_ptr.Value = 0x1010;
  stream.Add(unmap);
  Check("an unmapped region is forgotten", allocations.at(0x1000).Maps.empty());

  clSVMFreeCommand free;
  free.m_context.Key = CONTEXT;
  free.m_svm_pointer.Value = 0x1000;
  stream.Add(free);
  clEnqueueSVMFreeCommand enqueuedFree;
  enqueuedFree.m_command_queue.Key = QUEUE;
  enqueuedFree.m_svm_pointers.Value = {0x2000};
  stream.Add(enqueuedFree);
  Check("freed allocations are forgotten", allocations.empty());
}

void TestReleasedContextOfAllocation() {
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
  Check("the context of an allocation that was not freed is restored",
        std::find(plan.Released.begin(), plan.Released.end(), CONTEXT) != plan.Released.end());
}

void TestSemaphores() {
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
  Check("an export of a semaphore is written again with the semaphore",
        stream.Written() == std::vector<GITSKey>({1, 2, 3, 4, 5, 6, 7}));
  Check("an imported payload is held by the semaphore that exported it",
        stream.Tracker.PayloadOwner(501) == 500 && stream.Tracker.PayloadOwner(500) == 500);

  clEnqueueSignalSemaphoresKHRCommand signal;
  signal.m_command_queue.Key = QUEUE;
  signal.m_sema_objects.Key = {501};
  stream.Add(signal);
  Check("a signal of an import signals the payload of the export",
        stream.Tracker.Find(500)->Signaled && !stream.Tracker.Find(501)->Signaled &&
            stream.Tracker.Find(500)->Queue == QUEUE);
  clEnqueueWaitSemaphoresKHRCommand wait;
  wait.m_command_queue.Key = QUEUE;
  wait.m_sema_objects.Key = {500};
  stream.Add(wait);
  Check("a wait unsignals the payload", !stream.Tracker.Find(500)->Signaled);

  clReleaseSemaphoreKHRCommand release;
  release.m_sema_object.Key = 500;
  stream.Add(release);
  const StateTracker::RestorePlan plan = stream.Tracker.Plan();
  Check("the exporting semaphore of a live import is restored",
        plan.Released == std::vector<GITSKey>({500}) &&
            std::find(plan.Live.begin(), plan.Live.end(), 501) != plan.Live.end());
}

void TestImportedMemory() {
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
  Check("the Intel memory commands import the export they name",
        stream.Tracker.Find(600)->ImportedExport == 70 &&
            stream.Tracker.Find(601)->ImportedExport == 71);
}

void TestCompaction() {
  Stream stream;
  stream.Start();
  const GITSKey kernel = stream.Kernel(stream.Program());
  const GITSKey needed = stream.Buffer();
  stream.SetArgument(kernel, 0, needed);
  stream.ReleaseBuffer(needed);
  for (int i = 0; i < 3000; ++i) {
    stream.ReleaseBuffer(stream.Buffer());
  }
  Check("released objects nothing needs are forgotten", stream.Tracker.ReleasedCount() < 2000);
  Check("a released object a live one needs stays", stream.Tracker.Find(needed) != nullptr);
}

} // namespace

} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  TestStart();
  TestGlContextDevices();
  TestReleasedObjects();
  TestKernelArguments();
  TestClone();
  TestLaunchedPrograms();
  TestSubBuffer();
  TestUserEvents();
  TestFailedCommands();
  TestMaps();
  TestImageOfBuffer();
  TestContentsOwners();
  TestUses();
  TestRangeStart();
  TestAllocations();
  TestReleasedContextOfAllocation();
  TestSemaphores();
  TestImportedMemory();
  TestCompaction();
  if (g_Failures != 0) {
    std::cout << g_Failures << " state tracker test(s) failed" << std::endl;
    return 1;
  }
  std::cout << "All state tracker tests passed" << std::endl;
  return 0;
}
