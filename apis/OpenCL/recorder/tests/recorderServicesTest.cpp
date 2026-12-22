// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "applicationCallback.h"
#include "handleArgumentUpdaters.h"
#include "handleMapService.h"
#include "hostPtrObjectService.h"
#include "kernelArgKindService.h"
#include "programBinaryService.h"
#include "referenceCountService.h"
#include "usmCallReservations.h"
#include "usmMemoryService.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <future>
#include <iostream>
#include <map>
#include <set>
#include <stdexcept>
#include <utility>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

// Tests what the recorder keeps about the objects of an application, without an OpenCL
// driver and without a stream: the reference counts, the removal of the mapping of a handle
// with its object, what a kernel argument takes, the number of elements a command wrote,
// the program a binary came from, and what the host wrote to host and shared memory of unified
// shared memory. The handles are made-up addresses; nothing reads through them.

namespace gits::opencl {

namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

// Fails `what` and ends the process if `work` does not end within `timeout`: its threads still
// use the objects of the test.
void CheckEndsWithin(const char* what,
                     std::chrono::milliseconds timeout,
                     const std::function<void()>& work) {
  auto done = std::make_shared<std::promise<void>>();
  const std::future<void> ended = done->get_future();
  std::thread([&work, done] {
    work();
    done->set_value();
  }).detach();
  if (ended.wait_for(timeout) != std::future_status::ready) {
    Check(what, false);
    std::cout << g_Failures << " checks failed" << std::endl;
    std::_Exit(1);
  }
}

// An argument holding an object at `address` with the key `key`.
template <typename T>
HandleArgument<T> Object(uintptr_t address, GITSKey key) {
  HandleArgument<T> arg(reinterpret_cast<T>(address));
  arg.Key = key;
  return arg;
}

// What the recorder notes when a command created the object of `arg`.
template <typename T>
void Create(const HandleArgument<T>& arg) {
  HandleMapService::Get().SetKey(arg.Value, arg.Key);
  ReferenceCountService::Get().Create(arg.Key);
}

void TestReferenceCounts() {
  auto& counts = ReferenceCountService::Get();
  Check("an object whose creation was not observed is not counted", !counts.IsCounted(100));
  Check("releasing an object that is not counted is never its last reference",
        !counts.Release(100));
  counts.Retain(100);
  Check("retaining an object that is not counted does not start a count",
        !counts.IsCounted(100) && !counts.Release(100));

  counts.Create(101);
  Check("a created object is counted", counts.IsCounted(101));
  counts.Retain(101);
  Check("a release after a retain is not the last one", !counts.Release(101));
  Check("the release of the reference from the creation is the last one", counts.Release(101));
  Check("an object is no longer counted after its last release",
        !counts.IsCounted(101) && !counts.Release(101));
}

void TestMappingEndsWithObject() {
  auto& handleMap = HandleMapService::Get();
  const auto buffer = Object<cl_mem>(0x1000, 201);
  Create(buffer);
  RetainHandle(buffer);
  Check("an object with references left keeps its mapping",
        !ReleaseHandle(buffer) && handleMap.TryGetKey(buffer.Value) == 201);
  Check("the mapping goes with the last reference",
        ReleaseHandle(buffer) && handleMap.TryGetKey(buffer.Value) == 0);

  // The driver gave the address to a new object before the release of the earlier one
  // was noted.
  const auto first = Object<cl_mem>(0x2000, 202);
  const auto second = Object<cl_mem>(0x2000, 203);
  Create(first);
  Create(second);
  Check("the end of an object leaves the mapping of a later one at its address",
        ReleaseHandle(first) && handleMap.TryGetKey(second.Value) == 203);
  ReleaseHandle(second);

  const auto unknown = Object<cl_sampler>(0x3000, 204);
  handleMap.SetKey(unknown.Value, unknown.Key);
  Check("an object that is not counted keeps its mapping when it is released",
        !ReleaseHandle(unknown) && handleMap.TryGetKey(unknown.Value) == 204);
  handleMap.RemoveHandle(unknown.Value, unknown.Key);
}

// Unless the recorder maps handles (CaptureManager::MapsHandles), most objects keep the key 0.
void TestObjectsWithoutKeys() {
  auto& handleMap = HandleMapService::Get();
  const auto mapped = Object<cl_mem>(0x9000, 801);
  Create(mapped);
  const auto unmapped = Object<cl_mem>(0x9000, 0);
  RetainHandle(unmapped);
  Check("the release of an object without a key is never its last one", !ReleaseHandle(unmapped));
  Check("an object without a key leaves the count and the mapping of one at its address",
        handleMap.TryGetKey(mapped.Value) == 801 && ReleaseHandle(mapped) &&
            handleMap.TryGetKey(mapped.Value) == 0);
}

// A sub-buffer holds a reference to its buffer, whichever of the two the application
// releases first.
void TestSubBufferKeepsItsBuffer() {
  auto& handleMap = HandleMapService::Get();
  const auto buffer = Object<cl_mem>(0x7000, 501);
  const auto sub = Object<cl_mem>(0x7100, 502);
  Create(buffer);
  Create(sub);
  HoldParent(sub, buffer);
  Check("a buffer released before its sub-buffer keeps its mapping",
        !ReleaseHandle(buffer) && handleMap.TryGetKey(buffer.Value) == 501);
  Check("the last release of the sub-buffer ends both",
        ReleaseHandle(sub) && handleMap.TryGetKey(sub.Value) == 0 &&
            handleMap.TryGetKey(buffer.Value) == 0 && !ReferenceCountService::Get().IsCounted(501));

  const auto other = Object<cl_mem>(0x7000, 503);
  const auto otherSub = Object<cl_mem>(0x7100, 504);
  Create(other);
  Create(otherSub);
  HoldParent(otherSub, other);
  Check("a sub-buffer released first leaves its buffer",
        ReleaseHandle(otherSub) && handleMap.TryGetKey(other.Value) == 503);
  Check("which ends with its own last reference",
        ReleaseHandle(other) && handleMap.TryGetKey(other.Value) == 0);

  const auto unknown = Object<cl_mem>(0x7200, 505);
  const auto unknownSub = Object<cl_mem>(0x7300, 506);
  handleMap.SetKey(unknown.Value, unknown.Key);
  Create(unknownSub);
  HoldParent(unknownSub, unknown);
  Check("a buffer that is not counted keeps its mapping when its sub-buffer ends",
        ReleaseHandle(unknownSub) && handleMap.TryGetKey(unknown.Value) == 505);
  handleMap.RemoveHandle(unknown.Value, unknown.Key);
}

void TestHostPtrObjects() {
  HostPtrObjectService objects;
  Check("no object is kept at first", !objects.HasObjects() && !objects.Find(10));
  objects.Created(10, 0x10000, 4096, 77);
  objects.Derived(11, 10, 64);
  objects.Derived(12, 11, 16);
  objects.Derived(13, 99, 0);
  const auto sub = objects.Find(12);
  Check("an object made of a sub-buffer uses the memory of the buffer at both offsets",
        sub && sub->Root == 10 && sub->Address == 0x10000 && sub->Size == 4096 &&
            sub->Offset == 80);
  Check("an object made of an object that is not kept is not kept", !objects.Find(13));

  objects.SetKernelArg(5, 0, 11);
  objects.SetKernelArg(5, 1, 99);
  objects.SetKernelArg(5, 2, 12);
  objects.CloneKernel(5, 6);
  Check("a kernel reaches the kept objects of its arguments",
        objects.KernelObjects(5) == std::vector<GITSKey>{11, 12} &&
            objects.KernelObjects(6) == std::vector<GITSKey>{11, 12});
  objects.ClearKernelArg(5, 0);
  objects.SetKernelArg(5, 2, 99);
  Check("an argument set to another value no longer reaches the object",
        objects.KernelObjects(5).empty() && objects.KernelObjects(6).size() == 2);
  objects.RemoveKernel(6);
  Check("a removed kernel reaches nothing", objects.KernelObjects(6).empty());

  const auto unchecked = objects.TakeUnchecked(11);
  Check("the first use of any object of the memory takes its hash at creation",
        unchecked && unchecked->Address == 0x10000 && unchecked->Size == 4096 &&
            unchecked->Hash == 77);
  Check("later uses check nothing", !objects.TakeUnchecked(10) && !objects.TakeUnchecked(12));

  objects.Released(11);
  Check("a released sub-buffer is no longer kept", !objects.Find(11) && objects.Find(12));
  objects.Released(10);
  Check("objects made of a released buffer are no longer kept", !objects.Find(12));
  Check("the hash is that of the bytes",
        HostPtrObjectService::Hash("abc", 3) == HostPtrObjectService::Hash("abc", 3) &&
            HostPtrObjectService::Hash("abc", 3) != HostPtrObjectService::Hash("abd", 3));

  // The recorder forgets the memory with the object, also when a sub-buffer ends it.
  auto& kept = HostPtrObjectService::Get();
  const auto buffer = Object<cl_mem>(0x7400, 601);
  const auto subBuffer = Object<cl_mem>(0x7500, 602);
  Create(buffer);
  Create(subBuffer);
  HoldParent(subBuffer, buffer);
  kept.Created(601, 0x20000, 100, 1);
  kept.Derived(602, 601, 0);
  ReleaseHandle(buffer);
  Check("a buffer a sub-buffer holds keeps its memory", kept.Find(601).has_value());
  ReleaseHandle(subBuffer);
  Check("the last release of the sub-buffer forgets the memory",
        !kept.Find(601) && !kept.Find(602));

  // An image holds what it is made of, as a sub-buffer does, also a sub-buffer that holds its
  // buffer in turn.
  auto& handleMap = HandleMapService::Get();
  auto& counts = ReferenceCountService::Get();
  const auto imageBuffer = Object<cl_mem>(0x7600, 603);
  const auto image = Object<cl_mem>(0x7700, 604);
  Create(imageBuffer);
  Create(image);
  ImageDescArgument desc;
  desc.Value.buffer = imageBuffer.Value;
  desc.MemObjectKey = 603;
  HoldParent(image, desc);
  kept.Created(603, 0x30000, 100, 1);
  kept.Derived(604, 603, 0);
  Check("a buffer released before its image keeps its memory and its mapping",
        !ReleaseHandle(imageBuffer) && kept.Find(604).has_value() &&
            handleMap.TryGetKey(imageBuffer.Value) == 603);
  Check("the last release of the image forgets both",
        ReleaseHandle(image) && !kept.Find(603) && !kept.Find(604) &&
            handleMap.TryGetKey(imageBuffer.Value) == 0 && !counts.IsCounted(603));

  const auto chainBuffer = Object<cl_mem>(0x7800, 605);
  const auto chainSub = Object<cl_mem>(0x7900, 606);
  const auto chainImage = Object<cl_mem>(0x7a00, 607);
  Create(chainBuffer);
  Create(chainSub);
  Create(chainImage);
  HoldParent(chainSub, chainBuffer);
  ImageDescArgument subDesc;
  subDesc.Value.buffer = chainSub.Value;
  subDesc.MemObjectKey = 606;
  HoldParent(chainImage, subDesc);
  kept.Created(605, 0x40000, 100, 1);
  kept.Derived(606, 605, 0);
  kept.Derived(607, 606, 0);
  ReleaseHandle(chainBuffer);
  ReleaseHandle(chainSub);
  Check("an image of a sub-buffer keeps the sub-buffer and its buffer",
        kept.Find(607).has_value() && handleMap.TryGetKey(chainBuffer.Value) == 605 &&
            handleMap.TryGetKey(chainSub.Value) == 606);
  Check("the last release of the image forgets all three",
        ReleaseHandle(chainImage) && !kept.Find(605) && !kept.Find(607) &&
            handleMap.TryGetKey(chainBuffer.Value) == 0 &&
            handleMap.TryGetKey(chainSub.Value) == 0 && !counts.IsCounted(605) &&
            !counts.IsCounted(606));
}

void TestHostPtrFollowedObjects() {
  HostPtrObjectService objects;
  const auto handle = reinterpret_cast<cl_mem>(uintptr_t{0x9000});
  objects.Created(20, {handle, 0x30000, 4096, 7, std::nullopt});
  objects.Derived(21, 20, 1024);
  const auto sub = objects.Find(21);
  Check("a sub-buffer of a followed buffer is followed at its offset",
        sub && sub->Followed && sub->Handle == handle && sub->Address == 0x30000 &&
            sub->Offset == 1024 && !sub->Image);
  Check("followed memory is not checked", !objects.TakeUnchecked(21));

  HostImageLayout layout;
  layout.Type = CL_MEM_OBJECT_IMAGE2D;
  objects.Created(22, {handle, 0x40000, 64, 8, layout});
  Check("a followed image keeps its layout",
        objects.Find(22)->Image && objects.Find(22)->Image->Type == CL_MEM_OBJECT_IMAGE2D);
  const auto ignored = objects.DeviceIgnoresHostWrites(22);
  const auto image = objects.Find(22);
  Check("memory whose writes the device ignores is no longer followed, nor checked",
        ignored && ignored->Address == 0x40000 && ignored->Allocation == 8 && image &&
            !image->Followed && !objects.TakeUnchecked(22) && !objects.DeviceIgnoresHostWrites(22));
  const auto released = objects.Released(20);
  Check("the release of a followed object gives its memory to forget",
        released && released->Address == 0x30000 && released->Allocation == 7 && !objects.Find(21));
  Check("that of an object no longer followed gives nothing", !objects.Released(22));
}

// Whether `write` writes `region` at `origin` with the pitches, from the `size` bytes at
// `offset`.
bool SameWrite(const std::optional<HostImageWrite>& write,
               std::array<size_t, 3> origin,
               std::array<size_t, 3> region,
               size_t rowPitch,
               size_t slicePitch,
               uint64_t offset,
               size_t size) {
  return write && write->Origin == origin && write->Region == region &&
         write->RowPitch == rowPitch && write->SlicePitch == slicePitch &&
         write->Offset == offset && write->Size == size;
}

void TestCoveringImageWrites() {
  HostImageLayout image1D{CL_MEM_OBJECT_IMAGE1D, 8, 0, 0, 0, 4, 32, 32};
  Check("the pixels of a 1D image that hold the bytes are written",
        SameWrite(CoveringImageWrite(image1D, 5, 6), {1, 0, 0}, {2, 1, 1}, 0, 0, 4, 8));
  Check("bytes after the last pixel are in none", !CoveringImageWrite(image1D, 32, 4));

  // Rows of 4 pixels of 4 bytes, each followed by 16 bytes of padding.
  HostImageLayout image2D{CL_MEM_OBJECT_IMAGE2D, 4, 3, 0, 0, 4, 32, 96};
  Check("the row of a 2D image that holds the bytes is written whole",
        SameWrite(CoveringImageWrite(image2D, 40, 4), {0, 1, 0}, {4, 1, 1}, 32, 0, 32, 16));
  Check("the rows bytes run over are written",
        SameWrite(CoveringImageWrite(image2D, 20, 20), {0, 0, 0}, {4, 2, 1}, 32, 0, 0, 48));
  Check("bytes in the padding of a row are in none",
        !CoveringImageWrite(image2D, 20, 4) && !CoveringImageWrite(image2D, 90, 100));

  HostImageLayout array1D{CL_MEM_OBJECT_IMAGE1D_ARRAY, 2, 0, 0, 3, 4, 8, 16};
  Check("the image of a 1D array that holds the bytes is written",
        SameWrite(CoveringImageWrite(array1D, 17, 1), {0, 1, 0}, {2, 1, 1}, 0, 16, 16, 8));

  // Slices of 2 rows of 16 bytes, each followed by 16 bytes of padding.
  HostImageLayout image3D{CL_MEM_OBJECT_IMAGE3D, 2, 2, 3, 0, 4, 16, 48};
  Check("the row of one slice of a 3D image that holds the bytes is written",
        SameWrite(CoveringImageWrite(image3D, 66, 1), {0, 1, 1}, {2, 1, 1}, 16, 0, 64, 8));
  Check("the slices bytes run over are written whole",
        SameWrite(CoveringImageWrite(image3D, 40, 20), {0, 0, 0}, {2, 2, 2}, 16, 48, 0, 72));
  Check("bytes in the padding of a row of a slice are in none",
        !CoveringImageWrite(image3D, 30, 4));
}

// Threads retain and release one object the application holds a reference to: the object
// never ends, however the updates of the threads fall.
void TestSharedObjectFromThreads() {
  constexpr unsigned THREADS = 8;
  constexpr unsigned ROUNDS = 50000;
  auto& handleMap = HandleMapService::Get();
  const auto context = Object<cl_context>(0x4000, 301);
  Create(context);
  std::atomic<unsigned> ended{0};
  std::atomic<unsigned> unmapped{0};
  std::vector<std::thread> threads;
  for (unsigned thread = 0; thread < THREADS; ++thread) {
    threads.emplace_back([&] {
      for (unsigned round = 0; round < ROUNDS; ++round) {
        RetainHandle(context);
        if (handleMap.TryGetKey(context.Value) != context.Key) {
          ++unmapped;
        }
        if (ReleaseHandle(context)) {
          ++ended;
        }
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  Check("an object retained and released by several threads does not end",
        ended.load() == 0 && unmapped.load() == 0 &&
            handleMap.TryGetKey(context.Value) == context.Key);
  Check("its last release ends it",
        ReleaseHandle(context) && handleMap.TryGetKey(context.Value) == 0);
}

// One thread retains an object, another releases the references the first one took, each
// only after its retain was noted, as an application has to.
void TestRetainAndReleaseOnDifferentThreads() {
  constexpr unsigned ROUNDS = 200000;
  auto& handleMap = HandleMapService::Get();
  const auto queue = Object<cl_command_queue>(0x5000, 302);
  Create(queue);
  std::atomic<unsigned> retained{0};
  std::atomic<unsigned> ended{0};
  std::thread retainer([&] {
    for (unsigned round = 0; round < ROUNDS; ++round) {
      RetainHandle(queue);
      ++retained;
    }
  });
  std::thread releaser([&] {
    for (unsigned released = 0; released < ROUNDS; ++released) {
      while (retained.load() <= released) {
        std::this_thread::yield();
      }
      if (ReleaseHandle(queue)) {
        ++ended;
      }
    }
  });
  retainer.join();
  releaser.join();
  Check("releases that follow their retains on another thread do not end the object",
        ended.load() == 0 && handleMap.TryGetKey(queue.Value) == queue.Key);
  Check("its last release ends it", ReleaseHandle(queue) && handleMap.TryGetKey(queue.Value) == 0);
}

void TestKernelArgKinds() {
  struct Case {
    const char* What;
    cl_kernel_arg_address_qualifier Address;
    cl_kernel_arg_access_qualifier Access;
    const char* TypeName;
    KernelArgKind Expected;
  };
  constexpr cl_kernel_arg_address_qualifier GLOBAL = CL_KERNEL_ARG_ADDRESS_GLOBAL;
  constexpr cl_kernel_arg_address_qualifier PRIVATE = CL_KERNEL_ARG_ADDRESS_PRIVATE;
  constexpr cl_kernel_arg_access_qualifier NONE = CL_KERNEL_ARG_ACCESS_NONE;
  constexpr cl_kernel_arg_access_qualifier READ_ONLY = CL_KERNEL_ARG_ACCESS_READ_ONLY;
  const Case cases[] = {
      {"a pointer to global memory is a buffer", GLOBAL, NONE, "float*", KernelArgKind::MemObject},
      {"a pointer to constant memory is a buffer", CL_KERNEL_ARG_ADDRESS_CONSTANT, NONE, "float*",
       KernelArgKind::MemObject},
      {"a pointer to local memory takes no object", CL_KERNEL_ARG_ADDRESS_LOCAL, NONE, "float*",
       KernelArgKind::Data},
      // Drivers report the global address qualifier for an image or the private one.
      {"an image reported as global", GLOBAL, READ_ONLY, "image2d_t", KernelArgKind::MemObject},
      {"an image reported as private", PRIVATE, CL_KERNEL_ARG_ACCESS_WRITE_ONLY, "image3d_t",
       KernelArgKind::MemObject},
      {"an image whose type is declared through a typedef", PRIVATE, READ_ONLY, "tex_t",
       KernelArgKind::MemObject},
      {"an image that is read and written", PRIVATE, CL_KERNEL_ARG_ACCESS_READ_WRITE,
       "image1d_buffer_t", KernelArgKind::MemObject},
      // A pipe has the name of the type of its packets.
      {"a pipe reported as global", GLOBAL, READ_ONLY, "int", KernelArgKind::MemObject},
      {"a pipe reported as private", PRIVATE, CL_KERNEL_ARG_ACCESS_WRITE_ONLY, "int",
       KernelArgKind::MemObject},
      {"a sampler", PRIVATE, NONE, "sampler_t", KernelArgKind::Sampler},
      {"a sampler whose type is declared through a typedef is not told from data", PRIVATE, NONE,
       "my_sampler", KernelArgKind::Data},
      {"a struct whose name starts like that of an image", PRIVATE, NONE, "image_params",
       KernelArgKind::Data},
      {"a number whose type name starts like that of an image", PRIVATE, NONE, "image_id",
       KernelArgKind::Data},
      {"a name that starts like that of a sampler", PRIVATE, NONE, "sampler_tx",
       KernelArgKind::Data},
      {"a number", PRIVATE, NONE, "ulong", KernelArgKind::Data},
      {"a type name the driver did not give", PRIVATE, NONE, "", KernelArgKind::Data},
  };
  for (const Case& entry : cases) {
    Check(entry.What,
          GetKernelArgKind(entry.Address, entry.Access, entry.TypeName) == entry.Expected);
  }
}

void TestKernelArgKindsOfKernels() {
  auto& kinds = KernelArgKindService::Get();
  const auto kernel = Object<cl_kernel>(0x6000, 401);
  Create(kernel);
  Check("nothing is known about an argument that was not asked about", !kinds.Find(401, 0));
  kinds.Set(401, 0, KernelArgKind::MemObject);
  kinds.Set(401, 3, KernelArgKind::Sampler);
  Check("what an argument takes is kept by kernel and index",
        kinds.Find(401, 0) == KernelArgKind::MemObject &&
            kinds.Find(401, 3) == KernelArgKind::Sampler && !kinds.Find(401, 1) &&
            !kinds.Find(402, 0));
  RetainHandle(kernel);
  ReleaseHandle(kernel);
  Check("it is kept while the kernel has references", kinds.Find(401, 3) == KernelArgKind::Sampler);
  ReleaseHandle(kernel);
  Check("it goes with the last reference to the kernel",
        !kinds.Find(401, 0) && !kinds.Find(401, 3));
}

void TestWrittenCount() {
  const cl_uint few = 2;
  const cl_uint many = 9;
  const size_t bytes = 5;
  Check("the number the command reports", WrittenCount(4, &few) == 2);
  Check("no more than the array has room for", WrittenCount(4, &many) == 4);
  Check("a count of another type", WrittenCount(8, &bytes) == 5);
  Check("the room of the array if the command reports no number",
        WrittenCount(4, static_cast<const cl_uint*>(nullptr)) == 4);
}

void TestInteropContextProperties() {
  const auto platform = reinterpret_cast<cl_context_properties>(&g_Failures);
  const cl_context_properties none[] = {CL_CONTEXT_PLATFORM, platform, 0};
  const cl_context_properties shared[] = {
      CL_CONTEXT_PLATFORM, platform, CL_GL_CONTEXT_KHR, platform, CL_WGL_HDC_KHR, platform, 0};
  Check("a list without a property of another API names none",
        InteropContextPropertyName(none) == nullptr &&
            InteropContextPropertyName(nullptr) == nullptr);
  Check("the first property of another API is named",
        std::string_view(InteropContextPropertyName(shared)) == "CL_GL_CONTEXT_KHR");
  Check("no more elements than the list has are read",
        InteropContextPropertyName(shared, 3) == nullptr);
  const cl_context_properties value[] = {CL_CONTEXT_PLATFORM, CL_GL_CONTEXT_KHR, 0};
  Check("a value is not taken for a property of another API",
        InteropContextPropertyName(value) == nullptr);
  Check("a context shared with another API is refused, naming the property",
        InteropContextRefusal(shared, 7).find("CL_GL_CONTEXT_KHR") != std::string::npos);
  Check("a context without a property of another API is recorded",
        InteropContextRefusal(none, 3).empty() && InteropContextRefusal(nullptr, 0).empty());

  // The properties of OpenGL on Windows, when GITS records OpenGL as well.
  Check("the properties of OpenGL are not named when OpenGL is recorded",
        InteropContextPropertyName(shared, SIZE_MAX, true) == nullptr);
  const cl_context_properties egl[] = {CL_GL_CONTEXT_KHR, platform, CL_EGL_DISPLAY_KHR, platform,
                                       0};
  Check("a property of OpenGL that is not of Windows is named when OpenGL is recorded",
        std::string_view(InteropContextPropertyName(egl, SIZE_MAX, true)) == "CL_EGL_DISPLAY_KHR");
  Check("the OpenGL context is found among the properties",
        GlContextOfContextProperties(shared) == &g_Failures &&
            GlContextOfContextProperties(none) == nullptr &&
            GlContextOfContextProperties(shared, 3) == nullptr &&
            GlContextOfContextProperties(value) == nullptr);
  Check("the value of the OpenGL context is told from the names",
        IsContextGlContextValue(shared, 3) && !IsContextGlContextValue(shared, 2) &&
            !IsContextGlContextValue(shared, 5) && !IsContextGlContextValue(value, 1));
  Check("without the OpenGL recorder a context shared with OpenGL is refused",
        !GlObjectsRecorded() && InteropContextRefusal(shared, 7).find(
                                    "GITS does not record that API") != std::string::npos);

  // The OpenGL recorder knows the OpenGL context of `shared` and the texture 3 in its share group.
  auto& registry = stream::CrossApiObjectRegistry::Get();
  const uint64_t recordedContext = reinterpret_cast<uintptr_t>(&g_Failures);
  registry.SetRecordedKeyResolver(
      stream::StreamHeader::Api::API_OPENGL,
      [recordedContext](uint32_t kind, uint64_t scope, uint64_t value) -> uint64_t {
        if (kind == static_cast<uint32_t>(GlObject::Context)) {
          return value == recordedContext ? 9 : 0;
        }
        return kind == static_cast<uint32_t>(GlObject::Texture) && scope == recordedContext &&
                       value == 3
                   ? 12
                   : 0;
      });
  const cl_context_properties unrecorded[] = {
      CL_GL_CONTEXT_KHR, reinterpret_cast<cl_context_properties>(&recordedContext), 0};
  Check("a context shared with an OpenGL context GITS recorded is recorded",
        GlObjectsRecorded() && InteropContextRefusal(shared, 7).empty());
  Check("a context shared with an OpenGL context GITS did not record is refused",
        InteropContextRefusal(unrecorded, 3).find("OpenGL interceptor of GITS") !=
            std::string::npos);
  Check("an object of OpenGL has the key of the OpenGL recorder in the share group of its context",
        RecordedGlObjectKey(GlObject::Texture, &g_Failures, 3) == 12 &&
            RecordedGlObjectKey(GlObject::Buffer, &g_Failures, 3) == 0 &&
            RecordedGlObjectKey(GlObject::Texture, nullptr, 3) == 0);
  registry.SetRecordedKeyResolver(stream::StreamHeader::Api::API_OPENGL, nullptr);

  // The names have the values of the headers this platform includes.
  struct Declared {
    cl_context_properties Name;
    const char* Text;
  };
  const Declared declared[] = {
      {CL_GL_CONTEXT_KHR, "CL_GL_CONTEXT_KHR"},
      {CL_EGL_DISPLAY_KHR, "CL_EGL_DISPLAY_KHR"},
      {CL_GLX_DISPLAY_KHR, "CL_GLX_DISPLAY_KHR"},
      {CL_WGL_HDC_KHR, "CL_WGL_HDC_KHR"},
      {CL_CGL_SHAREGROUP_KHR, "CL_CGL_SHAREGROUP_KHR"},
#ifdef CL_CONTEXT_ADAPTER_D3D9_KHR
      {CL_CONTEXT_ADAPTER_D3D9_KHR, "CL_CONTEXT_ADAPTER_D3D9_KHR"},
      {CL_CONTEXT_ADAPTER_D3D9EX_KHR, "CL_CONTEXT_ADAPTER_D3D9EX_KHR"},
      {CL_CONTEXT_ADAPTER_DXVA_KHR, "CL_CONTEXT_ADAPTER_DXVA_KHR"},
      {CL_CONTEXT_D3D9_DEVICE_INTEL, "CL_CONTEXT_D3D9_DEVICE_INTEL"},
      {CL_CONTEXT_D3D9EX_DEVICE_INTEL, "CL_CONTEXT_D3D9EX_DEVICE_INTEL"},
      {CL_CONTEXT_DXVA_DEVICE_INTEL, "CL_CONTEXT_DXVA_DEVICE_INTEL"},
#endif
#ifdef CL_CONTEXT_D3D10_DEVICE_KHR
      {CL_CONTEXT_D3D10_DEVICE_KHR, "CL_CONTEXT_D3D10_DEVICE_KHR"},
#endif
#ifdef CL_CONTEXT_D3D11_DEVICE_KHR
      {CL_CONTEXT_D3D11_DEVICE_KHR, "CL_CONTEXT_D3D11_DEVICE_KHR"},
#endif
#ifdef CL_CONTEXT_VA_API_DISPLAY_INTEL
      {CL_CONTEXT_VA_API_DISPLAY_INTEL, "CL_CONTEXT_VA_API_DISPLAY_INTEL"},
#endif
  };
  for (const Declared& property : declared) {
    const cl_context_properties list[] = {property.Name, platform, 0};
    const char* name = InteropContextPropertyName(list);
    Check(property.Text, name != nullptr && std::string_view(name) == property.Text);
  }
}

void TestProgramBinarySources() {
  auto& binaries = ProgramBinaryService::Get();
  const unsigned char first[] = {1, 2, 3, 4};
  const unsigned char second[] = {5, 6, 7};
  const unsigned char* const returned[] = {first, nullptr, second};
  const size_t sizes[] = {sizeof(first), 9, sizeof(second)};
  binaries.Queried(701, binaries.Generation(701), {}, returned, sizes, 3);
  const auto found = binaries.Find(second, sizeof(second), 0);
  Check("a binary a query returned names its program and its place",
        found && found->Program == 701 && found->Index == 2);
  Check("the same bytes with another size are another binary",
        !binaries.Find(first, sizeof(first) - 1, 0));
  const unsigned char copy[] = {1, 2, 3, 4};
  Check("a binary is known by its bytes, not by its address",
        binaries.Find(copy, sizeof(copy), 0).has_value());
  const unsigned char rebuilt[] = {8, 9};
  const unsigned char* const requeried[] = {rebuilt};
  const size_t rebuiltSizes[] = {sizeof(rebuilt)};
  binaries.Queried(701, binaries.Generation(701), {}, requeried, rebuiltSizes, 1);
  Check("a later query of the program replaces the binary of each device it asks for",
        !binaries.Find(first, sizeof(first), 0) && binaries.Find(rebuilt, sizeof(rebuilt), 0));
  const auto kept = binaries.Find(second, sizeof(second), 0);
  Check("a device a later query does not ask for keeps its binary",
        kept && kept->Program == 701 && kept->Index == 2);
  const unsigned char* const skipped[] = {nullptr, nullptr, nullptr};
  binaries.Queried(701, binaries.Generation(701), {}, skipped, sizes, 3);
  Check("a null pointer asks for no binary",
        binaries.Find(second, sizeof(second), 0) && binaries.Find(rebuilt, sizeof(rebuilt), 0));
  const size_t noBinary[] = {sizeof(rebuilt), 0, 0};
  const unsigned char* const empty[] = {nullptr, nullptr, second};
  binaries.Queried(701, binaries.Generation(701), {}, empty, noBinary, 3);
  Check("a device without a binary has none from an earlier query",
        !binaries.Find(second, sizeof(second), 0));
  binaries.Queried(701, binaries.Generation(701), {}, returned, sizes, 3);
  binaries.BuildStarted(701);
  binaries.Queried(701, binaries.Generation(701), {}, requeried, rebuiltSizes, 1);
  binaries.BuildEnded(701, false);
  Check("a build the driver rejected keeps the binaries, and a query during it is not kept",
        binaries.Find(first, sizeof(first), 0) && binaries.Find(second, sizeof(second), 0) &&
            !binaries.Find(rebuilt, sizeof(rebuilt), 0));
  binaries.BuildStarted(701);
  binaries.BuildEnded(701, true);
  Check("a build that changed the program forgets the binaries queries of it returned before",
        !binaries.Find(first, sizeof(first), 0) && !binaries.Find(second, sizeof(second), 0));
  const uint64_t beforeRebuild = binaries.Generation(701);
  binaries.BuildStarted(701);
  binaries.BuildEnded(701, true);
  // The sizes of a rebuilt program may exceed the binaries, so a query from before is not read.
  binaries.Queried(701, beforeRebuild, {}, requeried, nullptr, 1);
  Check("a query from before a build that ended since is not kept",
        !binaries.Find(rebuilt, sizeof(rebuilt), 0));
  Check("rejected options or a build in progress leave the binaries as they were",
        !BuildChangesProgram(CL_INVALID_BUILD_OPTIONS) &&
            !BuildChangesProgram(CL_INVALID_COMPILER_OPTIONS) &&
            !BuildChangesProgram(CL_INVALID_OPERATION));
  Check("a build that succeeded, failed, ran out of resources or returned an unknown error "
        "changes them",
        BuildChangesProgram(CL_SUCCESS) && BuildChangesProgram(CL_BUILD_PROGRAM_FAILURE) &&
            BuildChangesProgram(CL_COMPILE_PROGRAM_FAILURE) &&
            BuildChangesProgram(CL_OUT_OF_RESOURCES) && BuildChangesProgram(-9999));
  binaries.Queried(701, binaries.Generation(701), {}, requeried, rebuiltSizes, 1);
  const unsigned char* const other[] = {rebuilt};
  binaries.Queried(702, binaries.Generation(702), {}, other, rebuiltSizes, 1);
  binaries.Queried(701, binaries.Generation(701), {}, requeried, rebuiltSizes, 0);
  const auto shared = binaries.Find(rebuilt, sizeof(rebuilt), 0);
  Check("bytes two programs returned name the program that returned them last",
        shared && shared->Program == 702);
  Check("an empty binary came from no program", !binaries.Find(rebuilt, 0, 0));

  // A program of the devices A (key 31) and B (key 32) returns the same binary for both.
  const unsigned char* const identical[] = {first, first};
  const size_t identicalSizes[] = {sizeof(first), sizeof(first)};
  binaries.Queried(703, binaries.Generation(703), {31, 32}, identical, identicalSizes, 2);
  const auto forA = binaries.Find(first, sizeof(first), 31);
  Check("the same binary of two devices is that of the device a new program passes it to",
        forA && forA->Program == 703 && forA->Index == 0 && forA->Device == 31);
  // A new program of B only passes the binary first, at the place of A in the program above.
  const auto onlyB = binaries.Find(first, sizeof(first), 32);
  Check("a new program of B only takes the binary of B, not that of the device at its place",
        onlyB && onlyB->Program == 703 && onlyB->Index == 1 && onlyB->Device == 32);
  binaries.Queried(704, binaries.Generation(704), {32, 31}, identical, identicalSizes, 2);
  const auto elsewhere = binaries.Find(first, sizeof(first), 33);
  const auto unknown = binaries.Find(first, sizeof(first), 0);
  Check("for another device or one without a key it is the binary returned last",
        elsewhere && elsewhere->Program == 704 && elsewhere->Index == 1 && unknown &&
            unknown->Program == 704 && unknown->Index == 1);
}

// A driver whose events are numbers: an event has ended once the test says so, and the
// references the service holds are counted.
struct FakeUsmDriver {
  uint64_t NextKey = 1;
  // The number of keys of each request, in order.
  std::vector<uint64_t> KeyRequests;
  std::map<uintptr_t, bool> Ended;
  std::map<uintptr_t, uintptr_t> Queues;
  std::map<uintptr_t, int> References;
  uintptr_t NextMarker = 1000;
  bool RefuseMarkers{};
  // Allocations the driver moved to a device and protects, by address.
  std::set<uint64_t> Protected;
  // The reads of protected memory through a device, which copy the memory of the test.
  size_t DeviceReads{};
  bool FailDeviceReads{};
  // Why the reads through a device fail, if the driver tells.
  std::string DeviceReadFailure;
  // Called after each read through a device copied the memory. It may replace itself.
  std::function<void()> AfterDeviceRead;
  // The values that are addresses of allocations.
  std::set<uint64_t> Addresses;
  // Called at the start of each call of the driver, other than Readable.
  std::function<void()> OnCall;
  // Called after each release of an event. It may replace itself.
  std::function<void()> AfterRelease;

  UsmDriver Get() {
    UsmDriver driver;
    driver.CreateCommandKeys = [this](uint64_t count) {
      KeyRequests.push_back(count);
      const uint64_t first = NextKey;
      NextKey += count;
      return first;
    };
    driver.Ended = [this](cl_event event) {
      Called();
      return Ended[Id(event)];
    };
    driver.QueueOf = [this](cl_event event) {
      Called();
      return reinterpret_cast<cl_command_queue>(Queues[Id(event)]);
    };
    driver.EnqueueMarker = [this](cl_command_queue queue) -> cl_event {
      Called();
      if (RefuseMarkers) {
        return nullptr;
      }
      const uintptr_t marker = NextMarker++;
      Queues[marker] = reinterpret_cast<uintptr_t>(queue);
      References[marker] = 1;
      return reinterpret_cast<cl_event>(marker);
    };
    driver.RetainEvent = [this](cl_event event) {
      Called();
      ++References[Id(event)];
    };
    driver.ReleaseEvent = [this](cl_event event) {
      Called();
      --References[Id(event)];
      if (const auto afterRelease = AfterRelease) {
        afterRelease();
      }
    };
    driver.Readable = [this](uint64_t address, size_t) { return Protected.count(address) == 0; };
    driver.ReadThroughDevice = [this](uint64_t address, uint8_t* destination, size_t size,
                                      std::string& failure) {
      ++DeviceReads;
      if (FailDeviceReads) {
        failure = DeviceReadFailure;
        return false;
      }
      std::memcpy(destination, reinterpret_cast<const uint8_t*>(address), size);
      if (const auto afterDeviceRead = AfterDeviceRead) {
        afterDeviceRead();
      }
      return true;
    };
    driver.IsAddress = [this](uint64_t value) { return Addresses.count(value) != 0; };
    return driver;
  }

  static uintptr_t Id(cl_event event) {
    return reinterpret_cast<uintptr_t>(event);
  }

  void Called() const {
    if (OnCall) {
      OnCall();
    }
  }
};

cl_event Event(uintptr_t id) {
  return reinterpret_cast<cl_event>(id);
}

cl_command_queue Queue(uintptr_t id) {
  return reinterpret_cast<cl_command_queue>(id);
}

uint64_t AddressOf(const std::vector<uint8_t>& memory, size_t offset = 0) {
  return reinterpret_cast<uintptr_t>(memory.data()) + offset;
}

// The offsets and sizes of the regions of `updates`, which hold one update.
std::vector<std::pair<uint64_t, size_t>> Regions(
    const std::vector<UsmMemoryService::Update>& updates) {
  std::vector<std::pair<uint64_t, size_t>> regions;
  if (updates.size() == 1) {
    for (const auto& region : updates[0].Regions) {
      regions.emplace_back(region.Offset, region.Data.size());
    }
  }
  return regions;
}

void TestUsmPagesTheHostWrote() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  UsmMemoryService usm;
  std::vector<uint8_t> memory(3 * PAGE + 100);
  usm.Allocated(AddressOf(memory), memory.size(), false);
  Check("zeroed memory has no update", usm.CaptureAt(AddressOf(memory, 50)).empty());
  Check("an address after the allocation is in none",
        !usm.Contains(AddressOf(memory, memory.size())) && usm.Contains(AddressOf(memory)));

  memory[10] = 1;
  memory[2 * PAGE + 5] = 2;
  memory[3 * PAGE + 99] = 3;
  const auto updates = usm.CaptureAt(AddressOf(memory, 50));
  Check("each changed page is in the update, adjacent pages in one region",
        Regions(updates) ==
            std::vector<std::pair<uint64_t, size_t>>{{0, PAGE}, {2 * PAGE, PAGE + 100}});
  Check("the update holds the bytes and the address of the allocation",
        updates.size() == 1 && updates[0].Address == AddressOf(memory) &&
            updates[0].Regions[0].Data[10] == 1 && updates[0].Regions[1].Data[PAGE + 99] == 3 &&
            updates[0].Events.empty());
  Check("pages are recorded once", usm.CaptureAt(AddressOf(memory)).empty());

  usm.Freed(AddressOf(memory));
  memory[0] = 4;
  Check("freed memory is not captured",
        usm.CaptureAt(AddressOf(memory)).empty() && !usm.HasAllocations());

  // The driver may give out memory again without zeroing it.
  usm.Allocated(AddressOf(memory), memory.size(), false);
  const auto given = usm.CaptureAt(AddressOf(memory));
  Check("the pages of a new allocation that are not zero are in the first update",
        Regions(given) ==
            std::vector<std::pair<uint64_t, size_t>>{{0, PAGE}, {2 * PAGE, PAGE + 100}});
}

void TestUsmDeviceWritesAreNotRecorded() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(2 * UsmMemoryService::PAGE_SIZE);
  usm.Allocated(AddressOf(memory), memory.size(), true);
  usm.SetKernelArg(5, 0, AddressOf(memory, 16));

  Check("a kernel without an event gets a marker",
        usm.WrittenByKernel(5, Queue(1), 11, nullptr, false) && driver.References[1000] == 1);
  memory[0] = 9;
  Check("memory a running kernel may write is not captured", usm.CaptureKernel(5).empty());
  driver.Ended[1000] = true;
  usm.Waited();
  Check("the marker is released once it ended", driver.References[1000] == 0);
  Check("what the device wrote is not recorded", usm.CaptureKernel(5).empty());
  memory[1] = 7;
  Check("what the host wrote after the wait is recorded",
        Regions(usm.CaptureKernel(5)) ==
            std::vector<std::pair<uint64_t, size_t>>{{0, UsmMemoryService::PAGE_SIZE}});

  usm.WrittenByKernel(5, Queue(1), 11, Event(50), false);
  driver.Ended[50] = true;
  memory[2] = 5;
  Check("a command found ended at a capture point wrote what changed",
        usm.CaptureKernel(5).empty() && driver.References[50] == 0);

  memory[3] = 6;
  Check("a command that ended before its call returned wrote what changed",
        usm.WrittenAt(AddressOf(memory, 3), Queue(1), 11, nullptr, true) &&
            usm.CaptureAt(AddressOf(memory)).empty() && driver.NextMarker == 1001);

  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  Check("a marker stands for the earlier commands of its queue",
        driver.References[1001] == 0 && driver.References[1002] == 1);
  usm.WrittenByKernel(5, Queue(2), 12, Event(51), false);
  Check("the event of the application is held",
        driver.References[51] == 1 && driver.References[1002] == 1);
  usm.Freed(AddressOf(memory));
  Check("freed memory releases its events",
        driver.References[1002] == 0 && driver.References[51] == 0);

  driver.RefuseMarkers = true;
  usm.Allocated(AddressOf(memory), memory.size(), true);
  Check("a refused marker is reported", !usm.WrittenByKernel(5, Queue(1), 11, nullptr, false));
}

void TestStatusThatTellsEnd() {
  const auto status = [](cl_int value) {
    InfoQueryArgument query;
    query.Capture(&value, sizeof(value));
    return StatusTellsEnd(query);
  };
  Check("a complete or failed event tells that its command ended",
        status(CL_COMPLETE) && status(CL_OUT_OF_RESOURCES));
  Check("a queued, submitted or running event does not",
        !status(CL_QUEUED) && !status(CL_SUBMITTED) && !status(CL_RUNNING));
  Check("a query without a value does not", !StatusTellsEnd(InfoQueryArgument{}));
}

void TestUsmCallbackOfAnEvent() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(UsmMemoryService::PAGE_SIZE);
  usm.Allocated(AddressOf(memory), memory.size(), false);
  usm.SetKernelArg(5, 1, AddressOf(memory));

  usm.WrittenByKernel(5, Queue(1), 11, Event(60), false);
  driver.Queues[61] = 1;
  usm.CallbackSet(Event(61));
  memory[0] = 1;
  driver.Ended[60] = true;
  usm.Waited();
  memory[1] = 2;
  const auto updates = usm.CaptureKernel(5);
  Check("after a callback of an event of the queue, what changed is recorded with the event of "
        "the command in the stream",
        updates.size() == 1 && updates[0].Events == std::vector<uint64_t>{1} &&
            updates[0].Regions.size() == 1);
  memory[2] = 3;
  const auto later = usm.CaptureKernel(5);
  Check("the event is named once", later.size() == 1 && later[0].Events.empty());
}

// A command that does not block reads the memory, as the source of a transfer.
void TestUsmReaders() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(UsmMemoryService::PAGE_SIZE);
  usm.Allocated(AddressOf(memory), memory.size(), true);
  usm.SetKernelArg(5, 1, AddressOf(memory));

  Check("a reader is kept", usm.ReadByCommandAt(AddressOf(memory, 8), Queue(1), 11, Event(90)) &&
                                driver.References[90] == 1);
  memory[100] = 1;
  const auto during = usm.CaptureKernel(5);
  Check("what the host wrote while a command reads the memory is recorded, without its event",
        during.size() == 1 && during[0].Events.empty());
  driver.Queues[90] = 1;
  usm.CallbackSet(Event(90));
  driver.Ended[90] = true;
  usm.Waited();
  memory[8] = 2;
  const auto updates = usm.CaptureKernel(5);
  Check("after a callback of the event of the reader, the next update waits for its event",
        updates.size() == 1 && updates[0].Events == std::vector<uint64_t>{1} &&
            driver.References[90] == 0);

  Check("a reader without an event gets a marker",
        usm.ReadByCommandAt(AddressOf(memory), Queue(2), 12, nullptr) &&
            driver.References[1000] == 1);
  driver.Ended[1000] = true;
  memory[300] = 3;
  usm.Waited();
  const auto later = usm.CaptureKernel(5);
  Check("a reader that ended without a callback hashes nothing again and is not waited for",
        later.size() == 1 && later[0].Events.empty() && driver.References[1000] == 0);
  Check("no reader of memory the service does not keep",
        usm.ReadByCommandAt(0x10, Queue(1), 11, Event(91)) && driver.References[91] == 0);
}

void TestUsmMemoryTheDriverProtects() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(2 * PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), true);
  usm.SetKernelArg(5, 0, address);

  memory[0] = 1;
  Check("what the host wrote before the driver protected the memory is recorded",
        usm.CaptureKernel(5).size() == 1);
  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  driver.Protected.insert(address);
  memory[PAGE] = 2;
  driver.Ended[1000] = true;
  usm.Waited();
  Check("protected memory is not captured", usm.CaptureKernel(5).empty());
  Check("a fault in protected memory hashes nothing", !usm.Faulted(address + 10));

  driver.Protected.erase(address);
  Check("a fault in memory the driver moved back hashes it", usm.Faulted(address + 10));
  Check("a fault elsewhere hashes nothing", !usm.Faulted(address + memory.size()));
  memory[1] = 3;
  Check("what the device wrote before the fault is not recorded, what the host wrote is",
        Regions(usm.CaptureKernel(5)) == std::vector<std::pair<uint64_t, size_t>>{{0, PAGE}} &&
            driver.DeviceReads == 0);
}

using Spans = std::vector<std::pair<uint64_t, size_t>>;

// The driver moves all shared memory to a device for a kernel with indirect access, also memory
// the host wrote after the last capture point that read it.
void TestUsmMemoryMovedBeforeItWasCaptured() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(2 * PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), true);

  memory[5] = 1;
  driver.Protected.insert(address);
  Check("what the host wrote before the memory was moved is read through the device",
        Regions(usm.CaptureAt(address)) == Spans{{0, PAGE}} && driver.DeviceReads == 1);
  Check("which seals the memory", usm.CaptureAt(address).empty() && driver.DeviceReads == 1);

  driver.Protected.erase(address);
  Check("a fault in memory no device wrote hashes nothing", !usm.Faulted(address + 5));
  memory[PAGE + 6] = 2;
  driver.Protected.insert(address);
  Check("and unseals it, as the host may write it before it is moved again",
        Regions(usm.CaptureAt(address)) == Spans{{PAGE, PAGE}} && driver.DeviceReads == 2);

  driver.Protected.erase(address);
  usm.Faulted(address);
  driver.Protected.insert(address);
  driver.FailDeviceReads = true;
  usm.CaptureAt(address);
  const auto failure = usm.Failure();
  Check("a read through the device that failed is a failure",
        failure && failure->find("through the device") != std::string::npos);

  UsmMemoryService refused(driver.Get());
  refused.Allocated(address, memory.size(), true);
  driver.DeviceReadFailure = "The device does not support cl_khr_priority_hints.";
  Check("one whose driver tells why is that failure",
        refused.CaptureAt(address).empty() && refused.Failure() == driver.DeviceReadFailure);
}

// A kernel with indirect access of another thread reaches an allocation once it is kept, and a
// read of it through a device needs what the caller keeps of it by its identity.
void TestUsmAllocationPublishedBeforeItIsFound() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(UsmMemoryService::PAGE_SIZE);
  uint64_t published = 0;
  bool foundBefore = true;
  const uint64_t id = usm.Allocated(AddressOf(memory), memory.size(), true, [&](uint64_t given) {
    published = given;
    foundBefore = usm.HasAllocations();
  });
  Check("an allocation is published with its identity before other threads may find it",
        id != 0 && published == id && !foundBefore);
}

void TestUsmReservedMemory() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), true);
  const UsmMemoryService::Captured captured = usm.ResolveAt(address);
  usm.Reserve(captured);
  memory[0] = 1;
  Check("other capture points leave reserved memory as it is", usm.CaptureAt(address).empty());
  usm.Unreserve(captured);
  Check("until the call that was to enqueue the commands failed",
        Regions(usm.CaptureAt(address)) == Spans{{0, PAGE}});

  usm.Reserve(captured);
  usm.WrittenAt(address, Queue(1), 11, nullptr, false, false, captured);
  memory[1] = 2;
  Check("WrittenAt turns the reservation into a pending command",
        usm.CaptureAt(address).empty() && driver.NextMarker == 1001);
  driver.Ended[1000] = true;
  usm.Waited();
  memory[2] = 3;
  Check("which is no reservation once it ended",
        Regions(usm.CaptureAt(address)) == Spans{{0, PAGE}});

  usm.SetIndirectAccess(5, true, true);
  const UsmMemoryService::Captured maybe = usm.ResolveKernel(5);
  usm.Reserve(maybe);
  memory[3] = 4;
  Check("memory the commands only may use is read through the device meanwhile",
        Regions(usm.CaptureAt(address)) == Spans{{0, PAGE}} && driver.DeviceReads == 1);
  Check("commands that surely use no memory take no marker",
        usm.WrittenByKernel(5, Queue(1), 11, nullptr, false, maybe) && driver.NextMarker == 1001);
  memory[4] = 5;
  Check("and the memory is read from the host after the call",
        Regions(usm.CaptureAt(address)) == Spans{{0, PAGE}} && driver.DeviceReads == 1);

  std::vector<uint8_t> argument(PAGE);
  usm.Allocated(AddressOf(argument), argument.size(), true);
  usm.SetKernelArg(6, 0, AddressOf(argument));
  usm.SetIndirectAccess(6, true, true);
  const UsmMemoryService::Captured reached = usm.ResolveKernel(6);
  usm.Reserve(reached);
  usm.WrittenByKernel(6, Queue(1), 11, nullptr, false, reached);
  memory[5] = 6;
  argument[0] = 1;
  Check("memory a kernel reaches only through indirect access is not pending, as another thread "
        "may write it",
        Regions(usm.CaptureAt(address)) == Spans{{0, PAGE}} &&
            usm.CaptureAt(AddressOf(argument)).empty() && driver.NextMarker == 1002);
  memory[6] = 7;
  driver.Ended[1001] = true;
  usm.Waited();
  Check("and a sync point does not take what changed in it for what the kernel wrote",
        Regions(usm.CaptureAt(address)) == Spans{{0, PAGE}});

  // A thread waits for a command that wrote the memory while another may use it.
  usm.WrittenAt(address, Queue(2), 12, nullptr, false);
  usm.Reserve(maybe);
  driver.Ended[1002] = true;
  usm.Waited();
  memory[7] = 8;
  Check("the sync point hashes the memory through the device, so the host's write after it is "
        "recorded",
        Regions(usm.CaptureAt(address)) == Spans{{0, PAGE}} && driver.DeviceReads == 3);
  usm.Unreserve(maybe);
}

// Memory the host could still write when a read through the device started, as a capture point
// reads memory another thread's commands only may use: the host may write it after the copy
// without a fault, and the driver may protect it for those commands before the read ends.
void TestUsmSealsOnlyMemoryProtectedThroughoutTheRead() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), true);
  usm.SetIndirectAccess(5, true, true);
  const UsmMemoryService::Captured maybe = usm.ResolveKernel(5);
  usm.Reserve(maybe);
  driver.AfterDeviceRead = [&] {
    driver.AfterDeviceRead = nullptr;
    memory[0] = 1;
    driver.Protected.insert(address);
  };
  Check("the copy holds nothing the host wrote",
        usm.CaptureAt(address).empty() && driver.DeviceReads == 1);
  usm.Unreserve(maybe);
  Check("and does not seal the memory, so what the host wrote after the copy is recorded",
        Regions(usm.CaptureAt(address)) == Spans{{0, PAGE}} && driver.DeviceReads == 2);
  Check("by a copy that seals it, as the memory was protected throughout",
        usm.CaptureAt(address).empty() && driver.DeviceReads == 2);
}

// The driver may run a callback of the application during a read through a device, on the thread
// of the read, whose calls reserve or free the memory the read copies.
void TestUsmCallbackDuringADeviceRead() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), true);
  const UsmMemoryService::Captured captured = usm.ResolveAt(address);
  driver.Protected.insert(address);
  memory[0] = 1;
  driver.AfterDeviceRead = [&] {
    driver.AfterDeviceRead = nullptr;
    usm.Reserve(captured);
    usm.Unreserve(captured);
  };
  Check("a reservation does not wait for the read, which is not kept but read again",
        Regions(usm.CaptureAt(address)) == Spans{{0, PAGE}} && driver.DeviceReads == 2 &&
            !usm.Failure());

  driver.Protected.erase(address);
  usm.Faulted(address);
  driver.Protected.insert(address);
  std::string refused;
  driver.AfterDeviceRead = [&] {
    driver.AfterDeviceRead = nullptr;
    try {
      usm.Freeing(address);
    } catch (const std::runtime_error& error) {
      refused = error.what();
    }
  };
  memory[1] = 2;
  const Spans recorded = Regions(usm.CaptureAt(address));
  Check("a free does not wait for the read, but stops the recording before the free, as the read "
        "may copy freed memory",
        refused.find("before the free") != std::string::npos && recorded == Spans{{0, PAGE}} &&
            driver.DeviceReads == 4);
}

// The driver may make a read through a device wait for a callback of the application it runs on
// another thread, whose calls reserve or free the memory the read copies.
void TestUsmCallbackOfAnotherThreadDuringADeviceRead() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), true);
  const UsmMemoryService::Captured captured = usm.ResolveAt(address);
  driver.Protected.insert(address);
  memory[0] = 1;
  std::future<void> callback;
  bool returned = false;
  const auto waitForCallback = [&](std::function<void()> calls) {
    driver.AfterDeviceRead = nullptr;
    callback = std::async(std::launch::async, [calls] {
      const UsmMemoryService::CallbackScope scope;
      calls();
    });
    returned = callback.wait_for(std::chrono::seconds(2)) == std::future_status::ready;
  };
  driver.AfterDeviceRead = [&] {
    waitForCallback([&] {
      usm.Reserve(captured);
      usm.Unreserve(captured);
    });
  };
  const Spans recorded = Regions(usm.CaptureAt(address));
  callback.get();
  Check("a reservation in the callback does not wait for the read, which is not kept but read "
        "again",
        returned && recorded == Spans{{0, PAGE}} && driver.DeviceReads == 2 && !usm.Failure());

  driver.Protected.erase(address);
  usm.Faulted(address);
  driver.Protected.insert(address);
  std::string refused;
  driver.AfterDeviceRead = [&] {
    waitForCallback([&] {
      try {
        usm.Freeing(address);
      } catch (const std::runtime_error& error) {
        refused = error.what();
      }
    });
  };
  memory[1] = 2;
  const Spans again = Regions(usm.CaptureAt(address));
  callback.get();
  Check("a free there does not wait for the read either, but stops the recording before the free",
        returned && refused.find("before the free") != std::string::npos &&
            again == Spans{{0, PAGE}} && driver.DeviceReads == 4);
}

// Two threads read the same shared memory through a device, and the driver runs a callback of the
// application during the first read of each, which reserves the memory.
void TestUsmCallbacksDuringDeviceReadsOfTwoThreads() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), true);
  const UsmMemoryService::Captured captured = usm.ResolveAt(address);
  driver.Protected.insert(address);
  memory[0] = 1;
  std::atomic<size_t> calls = 0;
  std::atomic<size_t> inside = 0;
  driver.AfterDeviceRead = [&] {
    if (calls++ >= 2) {
      return;
    }
    ++inside;
    const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(200);
    while (inside < 2 && std::chrono::steady_clock::now() < until) {
      std::this_thread::yield();
    }
    usm.Reserve(captured);
    usm.Unreserve(captured);
  };
  std::vector<UsmMemoryService::Update> updates;
  CheckEndsWithin("the reservations in callbacks during reads through a device of two threads "
                  "do not wait for each other",
                  std::chrono::seconds(10), [&] {
                    auto other = std::async(std::launch::async,
                                            [&usm, address] { return usm.CaptureAt(address); });
                    updates = usm.CaptureAt(address);
                    const auto others = other.get();
                    updates.insert(updates.end(), others.begin(), others.end());
                  });
  driver.AfterDeviceRead = nullptr;
  Check("as one thread reads through a device at a time, and what the host wrote is recorded once",
        Regions(updates) == Spans{{0, PAGE}} && !usm.Failure());
}

// The driver runs a callback of the application during a read through a device, which captures
// other shared memory the driver moved to a device.
void TestUsmDeviceReadInACallbackOfADeviceRead() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> first(PAGE);
  std::vector<uint8_t> second(PAGE);
  usm.Allocated(AddressOf(first), first.size(), true);
  usm.Allocated(AddressOf(second), second.size(), true);
  driver.Protected.insert(AddressOf(first));
  driver.Protected.insert(AddressOf(second));
  first[0] = 1;
  second[0] = 2;
  std::vector<UsmMemoryService::Update> nested;
  driver.AfterDeviceRead = [&] {
    driver.AfterDeviceRead = nullptr;
    nested = usm.CaptureAt(AddressOf(second));
  };
  CheckEndsWithin("a capture point in a callback during a read through a device ends",
                  std::chrono::seconds(10), [&] { usm.CaptureAt(AddressOf(first)); });
  const auto failure = usm.Failure();
  Check("and reads nothing through a device, which stops the recording",
        nested.empty() && driver.DeviceReads == 1 && failure &&
            failure->find("callback") != std::string::npos);
}

// The service releases the events it stopped holding before a read, and the driver may run a
// callback of the application in a release, on the thread of the read, whose calls reserve or
// free the memory to be read.
void TestUsmCallbackOfAReleaseBeforeARead() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  usm.SetHostWritesOnly(true, SIZE_MAX);
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), false);
  usm.SetKernelArg(5, 0, address);
  const UsmMemoryService::Captured captured = usm.ResolveAt(address);

  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  memory[100] = 0xAA;
  driver.Ended[1000] = true;
  bool reserved = false;
  driver.AfterRelease = [&] {
    driver.AfterRelease = nullptr;
    usm.Reserve(captured);
    usm.Unreserve(captured);
    reserved = true;
  };
  Check("a reservation in a callback of a release for the read does not wait for the read",
        usm.CaptureAt(address).empty() && reserved && driver.References[1000] == 0);
  memory[200] = 1;
  Check("and what the host wrote after it is recorded",
        Regions(usm.CaptureAt(address)) == Spans{{200, 1}} && !usm.Failure());

  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  driver.Ended[1001] = true;
  memory[300] = 2;
  uint64_t freed = 0;
  std::string refused;
  driver.AfterRelease = [&] {
    driver.AfterRelease = nullptr;
    try {
      freed = usm.Freeing(address);
    } catch (const std::runtime_error& error) {
      refused = error.what();
    }
  };
  const bool nothing = usm.CaptureAt(address).empty();
  Check("a free there comes before the read, which reads nothing then",
        nothing && freed != 0 && refused.empty() && !usm.Failure());
  usm.Freed(address, freed);
}

// The driver runs a callback of an event that tells the application a command that wrote shared
// memory ended, while another thread enqueues commands that may use the memory. The callback of
// the application then enqueues a command that uses shared memory the driver moved to a device.
void TestUsmDeviceReadsInACallbackOfAnEvent() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  usm.SetHostWritesOnly(true, SIZE_MAX);
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), true);
  usm.SetIndirectAccess(5, true, true);
  const UsmMemoryService::Captured maybe = usm.ResolveKernel(5);
  usm.WrittenAt(address, Queue(1), 11, nullptr, false);
  usm.Reserve(maybe);
  driver.Ended[1000] = true;
  {
    const UsmMemoryService::CallbackScope scope;
    usm.Waited();
  }
  const auto failure = usm.Failure();
  Check("a sync point in the callback reads no memory through a device, and stops the recording",
        failure && failure->find("callback") != std::string::npos && driver.DeviceReads == 0);
  usm.Unreserve(maybe);

  UsmMemoryService other(driver.Get());
  std::vector<uint8_t> moved(PAGE);
  other.Allocated(AddressOf(moved), moved.size(), true);
  driver.Protected.insert(AddressOf(moved));
  moved[0] = 1;
  std::vector<UsmMemoryService::Update> updates;
  {
    const UsmMemoryService::CallbackScope scope;
    updates = other.CaptureAt(AddressOf(moved));
  }
  Check("nor does a capture point there",
        updates.empty() && driver.DeviceReads == 0 && other.Failure().has_value());
  Check("which it does after the callback",
        Regions(other.CaptureAt(AddressOf(moved))) == Spans{{0, PAGE}} && driver.DeviceReads == 1);
}

// Another thread may free memory a capture point reaches.
void TestUsmMemoryBeingFreed() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), true);
  const uint64_t id = usm.Freeing(address);
  memory[0] = 1;
  Check("capture points leave memory being freed as it is",
        id != 0 && usm.CaptureAt(address).empty());
  usm.NotFreed(address, id);
  Check("and read it again once the free failed",
        Regions(usm.CaptureAt(address)) == Spans{{0, PAGE}});
  usm.Freed(address, usm.Freeing(address));
  Check("a free forgets it", !usm.HasAllocations() && usm.Freeing(address) == 0);

  usm.Allocated(address, memory.size(), true);
  driver.Protected.insert(address);
  std::future<uint64_t> freeing;
  driver.AfterDeviceRead = [&] {
    driver.AfterDeviceRead = nullptr;
    freeing = std::async(std::launch::async, [&usm, address] { return usm.Freeing(address); });
    freeing.wait_for(std::chrono::milliseconds(100));
  };
  const bool nothing = usm.CaptureAt(address).empty();
  const uint64_t freed = freeing.get();
  Check("a read that a free of another thread waited for is not kept, as its update would come "
        "after the free",
        nothing && freed != 0 && driver.DeviceReads == 1);
  usm.Freed(address, freed);

  FakeUsmDriver synced;
  UsmMemoryService waited(synced.Get());
  waited.Allocated(address, memory.size(), false);
  waited.SetKernelArg(5, 0, address);
  waited.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  memory[100] = 0xAA;
  const uint64_t notFreed = waited.Freeing(address);
  synced.Ended[1000] = true;
  waited.Waited();
  waited.NotFreed(address, notFreed);
  memory[200] = 1;
  Check("a free that failed hashes what a sync point left meanwhile, so what the host wrote "
        "after the free is recorded",
        Regions(waited.CaptureAt(address)) == Spans{{0, PAGE}});
  waited.Freed(address, waited.Freeing(address));
}

// Another thread frees the memory a kernel writes, once the kernel ended, and allocates memory at
// its place, while the service enqueues the marker of the kernel.
void TestUsmAllocatedWhereAWrittenOneWas() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), false);
  usm.SetKernelArg(5, 0, address);
  uint64_t again = 0;
  driver.OnCall = [&] {
    driver.OnCall = nullptr;
    usm.Freed(address, usm.Freeing(address));
    again = usm.Allocated(address, memory.size(), false);
  };
  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  memory[0] = 1;
  Check("the kernel does not write the memory allocated at the place of its own meanwhile",
        again != 0 && Regions(usm.CaptureAt(address)) == Spans{{0, PAGE}});
}

// A blocking write reads memory a kernel wrote, and its sync point comes while the memory is
// reserved, by the write itself and by an outer call of the thread whose driver ran the write in
// a callback. The host writes the memory once the call returned.
void TestUsmSyncPointOfReservedMemory(bool hostWritesOnly) {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  usm.SetHostWritesOnly(hostWritesOnly, SIZE_MAX);
  std::vector<uint8_t> memory(PAGE);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), false);
  usm.SetKernelArg(5, 0, address);
  const UsmMemoryService::Captured captured = usm.ResolveAt(address);
  const Spans hostWrite = hostWritesOnly ? Spans{{200, 1}} : Spans{{0, PAGE}};

  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  memory[100] = 0xAA;
  Check("the capture point of the write leaves memory a kernel may write as it is",
        usm.CaptureAt(address).empty());
  usm.Reserve(captured);
  driver.Ended[1000] = true;
  usm.Waited();
  usm.Unreserve(captured);
  memory[200] = 1;
  Check("the end of the reservation hashes what the sync point left, so what the host wrote "
        "after the call is recorded",
        Regions(usm.CaptureAt(address)) == hostWrite);

  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  memory[300] = 0xBB;
  usm.Reserve(captured);
  usm.Reserve(captured);
  driver.Ended[1001] = true;
  usm.Waited();
  usm.Unreserve(captured);
  Check("memory the outer call still reserves is left as it is", usm.CaptureAt(address).empty());
  usm.Unreserve(captured);
  memory[200] = 2;
  Check("until the last reservation ends", Regions(usm.CaptureAt(address)) == hostWrite);
}

// The driver runs a callback of the application during an enqueue, whose copy reserves memory of
// its own, its source and its destination together, also two places in one allocation.
void TestUsmReservationsOfEachCall() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> source(PAGE);
  std::vector<uint8_t> destination(PAGE);
  usm.Allocated(AddressOf(source), source.size(), false);
  usm.Allocated(AddressOf(destination), destination.size(), false);
  usm.SetKernelArg(5, 0, AddressOf(source));
  const auto copyOf = [&usm](uint64_t to, uint64_t from) {
    UsmMemoryService::Captured captured = usm.ResolveAt(from);
    const UsmMemoryService::Captured written = usm.ResolveAt(to);
    captured.insert(captured.end(), written.begin(), written.end());
    return captured;
  };
  UsmCallReservations calls;

  const UsmMemoryService::Captured kernel = usm.ResolveKernel(5);
  usm.Reserve(kernel);
  calls.Enter(kernel);
  const UsmMemoryService::Captured copy = copyOf(AddressOf(destination), AddressOf(source));
  usm.Reserve(copy);
  calls.Enter(copy);
  usm.WrittenAt(AddressOf(destination), Queue(1), 11, nullptr, true, false, calls.TakeInnermost());
  calls.Leave(usm);
  source[0] = 1;
  destination[0] = 2;
  Check("the copy in the callback drops its own reservations, the enqueue keeps its own",
        usm.CaptureAt(AddressOf(source)).empty() &&
            Regions(usm.CaptureAt(AddressOf(destination))) == Spans{{0, PAGE}});

  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false, calls.TakeInnermost());
  calls.Leave(usm);
  driver.Ended[1000] = true;
  usm.Waited();
  source[1] = 3;
  Check("which the call that follows what its commands write drops",
        Regions(usm.CaptureAt(AddressOf(source))) == Spans{{0, PAGE}} &&
            calls.TakeInnermost().empty());

  const UsmMemoryService::Captured within = copyOf(AddressOf(source, 100), AddressOf(source, 200));
  usm.Reserve(within);
  calls.Enter(within);
  usm.WrittenAt(AddressOf(source, 100), Queue(1), 11, nullptr, true, false, calls.TakeInnermost());
  calls.Leave(usm);
  source[2] = 4;
  Check("a copy within one allocation reserves it twice and drops both reservations",
        within.size() == 2 && Regions(usm.CaptureAt(AddressOf(source))) == Spans{{0, PAGE}});

  usm.Reserve(within);
  calls.Enter(within);
  calls.Leave(usm);
  source[3] = 5;
  Check("as does a copy that failed when its call leaves the wrapper",
        Regions(usm.CaptureAt(AddressOf(source))) == Spans{{0, PAGE}});
}

// A copy, `blocking` or not, reads memory a kernel wrote, and another thread's sync point comes
// while the copy reserves it. The call that follows what the copy writes drops the reservation of
// the source too, so it hashes the source, and what the host writes after the call is recorded.
void TestUsmSourceOfACopyAfterASyncPoint(bool blocking) {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  usm.SetHostWritesOnly(true, SIZE_MAX);
  std::vector<uint8_t> source(PAGE);
  std::vector<uint8_t> destination(PAGE);
  usm.Allocated(AddressOf(source), source.size(), false);
  usm.Allocated(AddressOf(destination), destination.size(), false);
  usm.SetKernelArg(5, 0, AddressOf(source));
  UsmMemoryService::Captured copy = usm.ResolveAt(AddressOf(source));
  const UsmMemoryService::Captured written = usm.ResolveAt(AddressOf(destination));
  copy.insert(copy.end(), written.begin(), written.end());

  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  source[100] = 0xAA;
  usm.Reserve(copy);
  driver.Ended[1000] = true;
  usm.Waited();
  usm.WrittenAt(AddressOf(destination), Queue(1), 11, nullptr, blocking, false, copy);
  source[200] = 1;
  Check(blocking ? "a blocking copy hashes the source the sync point left"
                 : "a copy that does not block hashes the source the sync point left",
        Regions(usm.CaptureAt(AddressOf(source))) == Spans{{200, 1}} && !usm.Failure());
}

// A kernel writes a field of a page, and the host another field of it after a sync point, or in
// a callback of an event, which the recorder runs after Waited.
void TestUsmHostWritesOnly(bool enabled) {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  usm.SetHostWritesOnly(enabled, SIZE_MAX);
  std::vector<uint8_t> memory(2 * PAGE + 20);
  usm.Allocated(AddressOf(memory), memory.size(), false);
  usm.SetKernelArg(5, 0, AddressOf(memory));
  memory[3] = 1;
  Check("memory no device wrote is recorded by pages",
        Regions(usm.CaptureKernel(5)) == Spans{{0, PAGE}});

  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  std::fill_n(&memory[100], 8, uint8_t{0xAA});
  driver.Ended[1000] = true;
  usm.Waited();
  memory[200] = 2;
  memory[2 * PAGE + 18] = 3;
  const auto updates = usm.CaptureKernel(5);
  if (!enabled) {
    Check("without host writes only, the pages are recorded with what the device wrote",
          Regions(updates) == Spans{{0, PAGE}, {2 * PAGE, 20}} &&
              updates[0].Regions[0].Data[100] == 0xAA);
    return;
  }
  Check("after a sync point only the bytes the host wrote are recorded",
        Regions(updates) == Spans{{200, 1}, {2 * PAGE + 18, 1}} &&
            updates[0].Regions[0].Data[0] == 2 && updates[0].Regions[1].Data[0] == 3);
  memory[208] = 4;
  memory[209] = 4;
  memory[223] = 4;
  memory[300] = 5;
  Check("bytes that touch are merged, bytes apart are not",
        Regions(usm.CaptureKernel(5)) == Spans{{208, 2}, {223, 1}, {300, 1}});

  usm.WrittenByKernel(5, Queue(1), 11, Event(70), false);
  driver.Queues[71] = 1;
  usm.CallbackSet(Event(71));
  memory[400] = 0xBB;
  driver.Ended[70] = true;
  usm.Waited();
  memory[500] = 6;
  const auto inCallback = usm.CaptureKernel(5);
  Check("what the host wrote in a callback is recorded without what the device wrote, and the "
        "update waits for the command",
        Regions(inCallback) == Spans{{500, 1}} && inCallback[0].Events.size() == 1);

  usm.WrittenByKernel(5, Queue(1), 11, Event(72), false);
  memory[600] = 0xCC;
  driver.Ended[72] = true;
  Check("a command found ended at a capture point is copied", usm.CaptureKernel(5).empty());
  memory[700] = 7;
  Check("and the host's write after it is recorded alone",
        Regions(usm.CaptureKernel(5)) == Spans{{700, 1}} && !usm.Failure());
}

// Two 32-bit fields share an 8-byte word: a kernel writes one and the host the other. A word
// that holds an address, before or after, is recorded whole, as the player translates it.
void TestUsmChangedBytes() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  usm.SetHostWritesOnly(true, SIZE_MAX);
  std::vector<uint8_t> memory(PAGE);
  usm.Allocated(AddressOf(memory), memory.size(), false);
  usm.SetKernelArg(5, 0, AddressOf(memory));
  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  std::fill_n(&memory[804], 4, uint8_t{0x11});
  driver.Ended[1000] = true;
  usm.Waited();
  memory[800] = 9;
  const auto field = usm.CaptureKernel(5);
  Check("the host's field is recorded without the device's in the same word",
        Regions(field) == Spans{{800, 1}} && field[0].Regions[0].Data[0] == 9);

  const uint64_t address = 0x0000'7FF0'1234'5600;
  driver.Addresses.insert(address);
  std::memcpy(&memory[808], &address, sizeof(address));
  Check("a word that holds an address is recorded whole",
        Regions(usm.CaptureKernel(5)) == Spans{{808, 8}});
  const uint64_t value = address + 0x10;
  std::memcpy(&memory[808], &value, sizeof(value));
  Check("a word that held an address is recorded whole",
        Regions(usm.CaptureKernel(5)) == Spans{{808, 8}});
  memory[817] = 1;
  Check("other words by the bytes that changed", Regions(usm.CaptureKernel(5)) == Spans{{817, 1}});
}

// A table holds addresses of other memory, which is freed and allocated again at the same place.
void TestUsmReusedAddresses(bool copied) {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  usm.SetHostWritesOnly(true, SIZE_MAX);
  std::vector<uint8_t> table(2 * PAGE);
  usm.Allocated(AddressOf(table), table.size(), false);
  usm.SetKernelArg(5, 0, AddressOf(table));
  if (copied) {
    usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
    driver.Ended[1000] = true;
    usm.Waited();
  }
  const uint64_t device = 0x0000'7FF0'0000'0000;
  const uint64_t other = 0x0000'7FF1'0000'0000;
  usm.Placed(device, PAGE);
  usm.Placed(other, PAGE);
  driver.Addresses.insert({device + 0x40, other});
  const uint64_t inDevice = device + 0x40;
  std::memcpy(&table[24], &other, sizeof(other));
  std::memcpy(&table[PAGE + 16], &inDevice, sizeof(inDevice));
  usm.CaptureKernel(5);

  usm.Placed(device, 2 * PAGE);
  const Spans expected = copied ? Spans{{PAGE + 16, sizeof(uint64_t)}} : Spans{{PAGE, PAGE}};
  Check(copied ? "an unchanged word that holds an address of memory allocated again is recorded"
               : "an unchanged page that holds an address of memory allocated again is recorded",
        Regions(usm.CaptureKernel(5)) == expected);
  Check("once", usm.CaptureKernel(5).empty());
  usm.Placed(0x0000'7FF2'0000'0000, PAGE);
  usm.Placed(other + PAGE, PAGE);
  Check("memory allocated where none was is not allocated again", usm.CaptureKernel(5).empty());
}

// The table is shared memory the driver kept protected since the service read it through a
// device.
void TestUsmReusedAddressesInSealedMemory() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  usm.SetHostWritesOnly(true, SIZE_MAX);
  std::vector<uint8_t> table(2 * PAGE);
  usm.Allocated(AddressOf(table), table.size(), true);
  usm.SetKernelArg(5, 0, AddressOf(table));
  const uint64_t device = 0x0000'7FF0'0000'0000;
  usm.Placed(device, PAGE);
  driver.Addresses.insert(device);
  std::memcpy(&table[PAGE + 16], &device, sizeof(device));
  driver.Protected.insert(AddressOf(table));
  usm.CaptureKernel(5);
  const size_t deviceReads = driver.DeviceReads;
  Check("sealed memory is not read again",
        usm.CaptureKernel(5).empty() && driver.DeviceReads == deviceReads);

  usm.Placed(device, 2 * PAGE);
  Check("an unchanged page of sealed memory that holds an address of memory allocated again is "
        "recorded",
        Regions(usm.CaptureKernel(5)) == Spans{{PAGE, PAGE}});
  Check("once, without another read",
        usm.CaptureKernel(5).empty() && driver.DeviceReads == deviceReads + 1);
}

void TestUsmCopiesFailClearly() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmDriver usmDriver = driver.Get();
  UsmMemoryService* service = nullptr;
  uint64_t faultAt = 0;
  bool isProtected = false;
  // An access faults on another thread while the service holds its lock.
  usmDriver.Readable = [&](uint64_t, size_t) {
    if (faultAt != 0) {
      std::thread([&] { service->Faulted(std::exchange(faultAt, 0)); }).join();
    }
    return !isProtected;
  };
  UsmMemoryService usm(usmDriver);
  service = &usm;
  usm.SetHostWritesOnly(true, PAGE);
  std::vector<uint8_t> memory(2 * PAGE);
  usm.Allocated(AddressOf(memory), memory.size(), true);
  usm.SetKernelArg(5, 0, AddressOf(memory));
  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  driver.Ended[1000] = true;
  usm.Waited();
  const auto failure = usm.Failure();
  Check("copies beyond the limit are a failure that names the option",
        failure && failure->find("more memory") != std::string::npos &&
            failure->find("OpenCL.Recorder.UsmHostWritesOnly") != std::string::npos);

  UsmMemoryService faulted(usmDriver);
  service = &faulted;
  faulted.SetHostWritesOnly(true, SIZE_MAX);
  faulted.Allocated(AddressOf(memory), memory.size(), true);
  // A command that may write the memory ended while the driver protected it.
  const auto deviceWrote = [&] {
    faulted.WrittenAt(AddressOf(memory), Queue(1), 11, nullptr, false);
    driver.Ended[driver.NextMarker - 1] = true;
    isProtected = true;
    faulted.Waited();
  };
  deviceWrote();
  isProtected = false;
  Check("a fault copies shared memory a device may have written",
        faulted.Faulted(AddressOf(memory, 8)));
  memory[1] = 1;
  Check("the host's write after the fault is recorded alone",
        Regions(faulted.CaptureAt(AddressOf(memory))) == Spans{{1, 1}});
  for (const size_t at : {PAGE + 8, PAGE + 64}) {
    deviceWrote();
    isProtected = false;
    memory[at - 8] = 2;
    Check("later faults copy again, the last into the copy the one before replaced",
          faulted.Faulted(AddressOf(memory, 8)));
    memory[at] = 3;
    Check("and the host's write after each is recorded alone",
          Regions(faulted.CaptureAt(AddressOf(memory))) == Spans{{at, 1}});
  }
  faultAt = AddressOf(memory, 8);
  faulted.CaptureAt(AddressOf(memory));
  Check("a fault the service had no lock for in memory no device wrote is no failure",
        !faulted.Failure().has_value());
  deviceWrote();
  faultAt = AddressOf(memory, 8);
  faulted.CaptureAt(AddressOf(memory));
  Check("one in memory a device may have written is a failure", faulted.Failure().has_value());
}

// Without copies, the hashes a fault takes before the host writes tell which pages it wrote.
void TestUsmMissedFaultsWithoutCopies() {
  FakeUsmDriver driver;
  UsmDriver usmDriver = driver.Get();
  UsmMemoryService* service = nullptr;
  std::vector<uint8_t> memory(UsmMemoryService::PAGE_SIZE);
  uint64_t faultAt = 0;
  bool isProtected = false;
  // An access faults on another thread while the service holds its lock, which it took after it
  // checked for faults it had no lock for, and writes once the handler returned.
  usmDriver.Readable = [&](uint64_t, size_t) {
    if (faultAt != 0) {
      std::thread([&] { service->Faulted(std::exchange(faultAt, 0)); }).join();
      ++memory[1];
    }
    return !isProtected;
  };
  UsmMemoryService usm(usmDriver);
  service = &usm;
  usm.SetHostWritesOnly(false, 0);
  usm.Allocated(AddressOf(memory), memory.size(), true);
  usm.CaptureAt(AddressOf(memory));
  // A command that may write the memory ended while the driver protected it.
  usm.WrittenAt(AddressOf(memory), Queue(1), 11, nullptr, false);
  driver.Ended[driver.NextMarker - 1] = true;
  isProtected = true;
  usm.Waited();
  isProtected = false;
  faultAt = AddressOf(memory, 8);
  const auto updates = usm.CaptureAt(AddressOf(memory));
  const auto failure = usm.Failure();
  Check("a fault the service had no lock for in memory a device wrote is a failure",
        faultAt == 0 && updates.empty() && failure &&
            failure->find("could not hash it first") != std::string::npos);
}

struct FreeCallbackSeen {
  UsmMemoryService* Service{};
  uint64_t Protected{}; // Shared memory the callback reaches, which only a device can read.
  int Calls{};
  cl_command_queue Queue{};
  cl_uint Count{};
  void** Pointers{};
  void* UserData{};
};

void CL_CALLBACK FreeCallback(cl_command_queue queue,
                              cl_uint count,
                              void* pointers[],
                              void* userData) {
  auto& seen = *static_cast<FreeCallbackSeen*>(userData);
  ++seen.Calls;
  seen.Queue = queue;
  seen.Count = count;
  seen.Pointers = pointers;
  seen.UserData = userData;
  seen.Service->CaptureAt(seen.Protected);
}

// The callback of a free of shared virtual memory the driver gets.
void TestApplicationCallbacks() {
  using Free = void(CL_CALLBACK*)(cl_command_queue, cl_uint, void*[], void*);
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(UsmMemoryService::PAGE_SIZE);
  usm.Allocated(AddressOf(memory), memory.size(), true);
  driver.Protected.insert(AddressOf(memory));
  FreeCallbackSeen seen{&usm, AddressOf(memory)};
  void* pointers[] = {memory.data()};

  const ApplicationCallback<Free> unrecorded(&FreeCallback, &seen, CallbackCalls::Once, false);
  Check("without a stream, the application's",
        unrecorded.Callback() == &FreeCallback && unrecorded.UserData() == &seen);
  {
    ApplicationCallback<Free> recorded(&FreeCallback, &seen, CallbackCalls::Once, true);
    Check("with one, the recorder's",
          recorded.Callback() != &FreeCallback && recorded.UserData() != &seen);
    // During the call that gives it.
    recorded.Callback()(Queue(1), 1, pointers, recorded.UserData());
    recorded.Taken(true);
  }
  Check("which calls the application's with its arguments and user data",
        seen.Calls == 1 && seen.Queue == Queue(1) && seen.Count == 1 && seen.Pointers == pointers &&
            seen.UserData == &seen);
  const auto failure = usm.Failure();
  Check("in a callback scope, where the service reads no memory through a device",
        failure && failure->find("callback of the application") != std::string::npos &&
            driver.DeviceReads == 0);
  {
    ApplicationCallback<Free> rejected(&FreeCallback, &seen, CallbackCalls::Once, true);
    rejected.Taken(false);
  }
  Check("one the driver did not take is freed uncalled", seen.Calls == 1);
}

// The driver runs a callback of the application during a read through a device, on the thread
// of the read, which writes other shared memory a device wrote.
void TestUsmHostWriteInACallbackOfADeviceRead() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> read(PAGE);
  std::vector<uint8_t> written(PAGE);
  usm.Allocated(AddressOf(read), read.size(), true);
  usm.Allocated(AddressOf(written), written.size(), true);
  usm.SetKernelArg(5, 0, AddressOf(written));
  usm.CaptureKernel(5);
  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  driver.Protected.insert(AddressOf(written));
  written[0] = 1;
  driver.Ended[1000] = true;
  usm.Waited();
  driver.Protected.insert(AddressOf(read));
  bool faulted = false;
  driver.AfterDeviceRead = [&] {
    driver.AfterDeviceRead = nullptr;
    const UsmMemoryService::CallbackScope scope;
    driver.Protected.erase(AddressOf(written));
    faulted = usm.Faulted(AddressOf(written));
    written[1] = 2;
  };
  usm.CaptureAt(AddressOf(read));
  Check("a fault of the callback hashes the memory, so what the host wrote in it is recorded",
        faulted && Regions(usm.CaptureAt(AddressOf(written))) == Spans{{0, PAGE}} &&
            driver.DeviceReads == 1 && !usm.Failure());
}

// A fault the service had no lock for once it read the memory leaves its copy as the spare one,
// which the next fault copies into, so its bytes count once.
void TestUsmMissedFaultKeepsItsCopy() {
  constexpr size_t SIZE = 16 << 20;
  FakeUsmDriver driver;
  UsmDriver usmDriver = driver.Get();
  UsmMemoryService* service = nullptr;
  std::vector<uint8_t> memory(SIZE);
  std::atomic<bool> hold{false};
  std::atomic<std::thread::id> holderId;
  std::thread holder;
  bool isProtected = false;
  usmDriver.Readable = [&](uint64_t, size_t) {
    if (hold.exchange(false)) {
      // The fault holds the lock; the other thread takes it while the fault reads the memory.
      holder = std::thread([&] {
        holderId = std::this_thread::get_id();
        service->CaptureAt(AddressOf(memory));
      });
    } else if (std::this_thread::get_id() == holderId.load()) {
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
    }
    return !isProtected;
  };
  UsmMemoryService usm(usmDriver);
  service = &usm;
  // The copy of the allocation and that of a fault.
  usm.SetHostWritesOnly(true, 2 * SIZE);
  usm.Allocated(AddressOf(memory), SIZE, false);
  // A command that may write the memory ended while the driver protected it.
  const auto deviceWrote = [&] {
    usm.WrittenAt(AddressOf(memory), Queue(1), 11, nullptr, false);
    driver.Ended[driver.NextMarker - 1] = true;
    isProtected = true;
    usm.Waited();
    isProtected = false;
  };
  deviceWrote();
  hold = true;
  Check("a fault the service had no lock for after the read keeps no hashes",
        !usm.Faulted(AddressOf(memory)));
  holder.join();
  deviceWrote();
  Check("its copy is the spare one, into which the next fault copies",
        !usm.Failure() && usm.Faulted(AddressOf(memory)) && !usm.Failure());
}

#ifdef _WIN32
// Memory that faults at the first access, as memory a driver protects does. The handler of the
// fault calls g_OnFault and makes the memory readable.
uint8_t* g_FaultingMemory = nullptr;
size_t g_FaultingSize = 0;
std::function<void()> g_OnFault;

LONG CALLBACK FaultingMemoryHandler(EXCEPTION_POINTERS* exception) {
  const EXCEPTION_RECORD* record = exception->ExceptionRecord;
  const auto start = reinterpret_cast<ULONG_PTR>(g_FaultingMemory);
  if (record->ExceptionCode != EXCEPTION_ACCESS_VIOLATION || record->NumberParameters < 2 ||
      record->ExceptionInformation[1] - start >= g_FaultingSize) {
    return EXCEPTION_CONTINUE_SEARCH;
  }
  if (g_OnFault) {
    g_OnFault();
  }
  DWORD protection = 0;
  VirtualProtect(g_FaultingMemory, g_FaultingSize, PAGE_READWRITE, &protection);
  return EXCEPTION_CONTINUE_EXECUTION;
}

// A read of memory may fault into the handler of a driver, which may wait for a thread that
// waits for the lock of the service, such as one that runs a callback of an event.
void TestUsmReadsWithoutTheLock() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  usm.SetHostWritesOnly(true, SIZE_MAX);
  g_FaultingSize = 2 * PAGE;
  g_FaultingMemory = static_cast<uint8_t*>(
      VirtualAlloc(nullptr, g_FaultingSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  const uint64_t address = reinterpret_cast<uintptr_t>(g_FaultingMemory);
  usm.Allocated(address, g_FaultingSize, true);
  usm.SetKernelArg(5, 0, address);
  size_t faults = 0;
  size_t locked = 0;
  g_OnFault = [&] {
    ++faults;
    auto probe = std::async(std::launch::async, [&usm, address] { usm.Contains(address); });
    if (probe.wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
      ++locked;
    }
  };
  void* handler = AddVectoredExceptionHandler(1, FaultingMemoryHandler);
  const auto protect = [] {
    DWORD protection = 0;
    VirtualProtect(g_FaultingMemory, g_FaultingSize, PAGE_NOACCESS, &protection);
  };

  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  g_FaultingMemory[10] = 1;
  driver.Ended[1000] = true;
  protect();
  usm.Waited();
  g_FaultingMemory[20] = 2;
  protect();
  const auto updates = usm.CaptureKernel(5);
  RemoveVectoredExceptionHandler(handler);
  g_OnFault = nullptr;
  Check("the service reads memory without its lock at sync and capture points",
        faults == 2 && locked == 0);
  Check("and keeps what it read", Regions(updates) == Spans{{20, 1}});
  usm.Freed(address);
  VirtualFree(g_FaultingMemory, 0, MEM_RELEASE);
}

// A read from the host while a device uses the memory makes the driver move the memory back.
void TestUsmReserveWaitsForReads() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  g_FaultingSize = UsmMemoryService::PAGE_SIZE;
  g_FaultingMemory = static_cast<uint8_t*>(
      VirtualAlloc(nullptr, g_FaultingSize, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE));
  const uint64_t address = reinterpret_cast<uintptr_t>(g_FaultingMemory);
  usm.Allocated(address, g_FaultingSize, true);
  g_FaultingMemory[0] = 1;
  const UsmMemoryService::Captured captured = usm.ResolveAt(address);
  std::future<void> reserve;
  bool waited = false;
  g_OnFault = [&] {
    reserve = std::async(std::launch::async, [&usm, &captured] { usm.Reserve(captured); });
    waited = reserve.wait_for(std::chrono::milliseconds(100)) == std::future_status::timeout;
  };
  void* handler = AddVectoredExceptionHandler(1, FaultingMemoryHandler);
  DWORD protection = 0;
  VirtualProtect(g_FaultingMemory, g_FaultingSize, PAGE_NOACCESS, &protection);
  const auto updates = usm.CaptureAt(address);
  RemoveVectoredExceptionHandler(handler);
  g_OnFault = nullptr;
  Check("a reservation waits for a read from the host another thread started",
        waited && reserve.valid() &&
            reserve.wait_for(std::chrono::seconds(5)) == std::future_status::ready);
  Check("which keeps nothing once the memory is reserved", updates.empty());
  usm.Unreserve(captured);
  usm.Freed(address);
  VirtualFree(g_FaultingMemory, 0, MEM_RELEASE);
}
#endif

void TestUsmReachOfKernels() {
  UsmMemoryService usm;
  std::vector<uint8_t> host(64);
  std::vector<uint8_t> shared(64);
  std::vector<uint8_t> listed(64);
  usm.Allocated(AddressOf(host), host.size(), false);
  usm.Allocated(AddressOf(shared), shared.size(), true);
  usm.Allocated(AddressOf(listed), listed.size(), false);
  const auto touch = [&] {
    ++host[0];
    ++shared[0];
    ++listed[0];
  };
  const auto addresses = [](const std::vector<UsmMemoryService::Update>& updates) {
    std::vector<uint64_t> result;
    for (const auto& update : updates) {
      result.push_back(update.Address);
    }
    std::sort(result.begin(), result.end());
    return result;
  };
  const auto sorted = [](std::vector<uint64_t> values) {
    std::sort(values.begin(), values.end());
    return values;
  };

  touch();
  Check("a kernel without arguments reaches nothing", usm.CaptureKernel(7).empty());
  usm.SetIndirectAccess(7, true, true);
  Check("indirect shared access reaches every shared allocation",
        addresses(usm.CaptureKernel(7)) == std::vector<uint64_t>{AddressOf(shared)});
  usm.SetKernelPointers(7, CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL, {AddressOf(listed, 8)});
  touch();
  Check("the listed allocations are reached",
        addresses(usm.CaptureKernel(7)) == sorted({AddressOf(shared), AddressOf(listed)}));
  usm.SetIndirectAccess(7, true, false);
  usm.SetIndirectAccess(7, false, true);
  touch();
  Check("indirect host access reaches every host allocation",
        addresses(usm.CaptureKernel(7)) == sorted({AddressOf(host), AddressOf(listed)}));

  usm.SetIndirectAccess(7, false, false);
  usm.SetKernelPointers(7, CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL, {});
  usm.SetKernelArg(7, 2, AddressOf(shared, 63));
  usm.CloneKernel(7, 8);
  usm.ClearKernelArg(7, 2);
  touch();
  Check("a clone keeps the arguments of its kernel",
        usm.CaptureKernel(7).empty() &&
            addresses(usm.CaptureKernel(8)) == std::vector<uint64_t>{AddressOf(shared)});
  usm.RemoveKernel(8);
  touch();
  Check("a removed kernel reaches nothing", usm.CaptureKernel(8).empty());
}

// Whether `records` are `expected`: key, released key, queue and event.
bool SameRecords(const std::vector<UsmMemoryService::EventRecord>& records,
                 const std::vector<UsmMemoryService::EventRecord>& expected) {
  return std::equal(records.begin(), records.end(), expected.begin(), expected.end(),
                    [](const auto& a, const auto& b) {
                      return a.Key == b.Key && a.Released == b.Released &&
                             a.QueueKey == b.QueueKey && a.Event == b.Event;
                    });
}

void TestUsmEventsInTheStream() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> first(64);
  std::vector<uint8_t> second(64);
  usm.Allocated(AddressOf(first), first.size(), false);
  usm.Allocated(AddressOf(second), second.size(), true);
  usm.SetKernelArg(5, 0, AddressOf(first));
  usm.SetKernelArg(5, 1, AddressOf(second));

  usm.WrittenByKernel(5, Queue(1), 11, Event(60), false);
  Check("the event of the application is held and in the stream once for all the memory of the "
        "command",
        SameRecords(usm.TakeEventRecords(true), {{1, 0, 11, Event(60)}}) &&
            driver.References[60] == 1);
  usm.WrittenByKernel(5, Queue(2), 12, nullptr, false);
  Check("a marker is in the stream with its queue",
        SameRecords(usm.TakeEventRecords(true), {{2, 0, 12, nullptr}}));
  usm.WrittenByKernel(5, Queue(2), 12, nullptr, false);
  Check("the marker it stands for is released after the memory it was pending for",
        SameRecords(usm.TakeEventRecords(true), {{3, 0, 12, nullptr}, {4, 2, 0, nullptr}}));
  driver.Ended[60] = true;
  usm.Waited();
  Check("a release is not taken with the held events only",
        usm.TakeEventRecords(false).empty() && driver.NextKey == 5);
  Check("an event is released once its command ended for all the memory, at a key taken then",
        SameRecords(usm.TakeEventRecords(true), {{5, 1, 0, nullptr}}));

  // The application learns from a callback that the marker's command ended.
  driver.Queues[70] = 2;
  usm.CallbackSet(Event(70));
  driver.Ended[1001] = true;
  usm.Waited();
  Check("the event of a command that ended while a callback was set stays in the stream",
        usm.TakeEventRecords(true).empty() && driver.References[1001] == 0);
  first[0] = 1;
  const auto updates = usm.CaptureAt(AddressOf(first));
  Check("the update waits for the event", updates.size() == 1 && updates[0].Key == 6 &&
                                              updates[0].Events == std::vector<uint64_t>{3} &&
                                              usm.TakeEventRecords(true).empty());
  second[0] = 1;
  const auto later = usm.CaptureAt(AddressOf(second));
  Check("the event is released after the last update that waits for it",
        later.size() == 1 && later[0].Key == 7 && later[0].Events == std::vector<uint64_t>{3} &&
            SameRecords(usm.TakeEventRecords(true), {{8, 3, 0, nullptr}}));

  usm.WrittenByKernel(5, Queue(1), 11, Event(61), false);
  usm.Freed(AddressOf(first));
  Check("a free keeps the event for the memory that is not freed",
        SameRecords(usm.TakeEventRecords(true), {{9, 0, 11, Event(61)}}));
  usm.Freed(AddressOf(second));
  Check("the event is released once all its memory is freed",
        SameRecords(usm.TakeEventRecords(true), {{10, 9, 0, nullptr}}) &&
            driver.References[61] == 0);
}

void TestUsmFreeOfAnotherAllocation() {
  UsmMemoryService usm;
  std::vector<uint8_t> memory(64);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), false);
  const uint64_t freed = usm.AllocationAt(address);
  // Another thread got the memory from the driver as soon as it was freed.
  usm.Allocated(address, 32, true);
  const uint64_t later = usm.AllocationAt(address);
  Check("an allocation at the address of a freed one has another identity",
        freed != 0 && later != 0 && later != freed);
  usm.Freed(address, freed);
  Check("a free keeps the allocation another thread made at the same address",
        usm.Contains(address) && usm.AllocationAt(address) == later);
  usm.Freed(address, later);
  Check("a free forgets its own allocation",
        !usm.Contains(address) && usm.AllocationAt(address) == 0 && !usm.HasAllocations());
}

void TestUsmMemoryOfMemObjects() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  UsmMemoryService usm;
  std::vector<uint8_t> memory(2 * PAGE);
  memory[5] = 1;
  const uint64_t address = AddressOf(memory);
  const uint64_t id = usm.AllocatedForMemObject(address, memory.size(), 40);
  Check("the memory of a memory object is hashed when the object is created",
        id != 0 && usm.CaptureAt(address, true).empty());
  Check("memory another memory object uses is refused",
        usm.AllocatedForMemObject(AddressOf(memory, PAGE), 16, 41) == 0);
  Check("the memory of a memory object is no unified shared memory",
        !usm.Contains(address) && usm.AllocationAt(address) == 0);

  memory[PAGE + 1] = 2;
  Check("capture points of unified shared memory leave it out", usm.CaptureAt(address).empty());
  const auto updates = usm.CaptureAt(address, true);
  Check("a capture point of memory objects records what the host wrote, with the object",
        Regions(updates) == std::vector<std::pair<uint64_t, size_t>>{{PAGE, PAGE}} &&
            updates[0].MemObject == 40 && updates[0].Address == address);

  usm.SetKernelArg(5, 0, AddressOf(memory, 16));
  memory[0] = 3;
  Check("a kernel argument set to the memory reaches it only for memory objects",
        usm.CaptureKernel(5).empty() && Regions(usm.CaptureKernel(5, true)) ==
                                            std::vector<std::pair<uint64_t, size_t>>{{0, PAGE}});

  usm.Freed(address, id);
  memory[1] = 4;
  Check("the memory of a released object is not captured",
        usm.CaptureAt(address, true).empty() && !usm.HasAllocations());

  // The last release of a sub-buffer of a followed buffer forgets the memory of both.
  auto& kept = HostPtrObjectService::Get();
  auto& service = UsmMemoryService::Get();
  const auto buffer = Object<cl_mem>(0x7600, 603);
  const auto subBuffer = Object<cl_mem>(0x7700, 604);
  Create(buffer);
  Create(subBuffer);
  HoldParent(subBuffer, buffer);
  kept.Created(603, {buffer.Value, address, memory.size(),
                     service.AllocatedForMemObject(address, memory.size(), 603), std::nullopt});
  kept.Derived(604, 603, PAGE);
  ReleaseHandle(buffer);
  ReleaseHandle(subBuffer);
  const uint64_t again = service.AllocatedForMemObject(address, memory.size(), 605);
  Check("the last release of a followed object forgets its memory",
        !kept.Find(603) && !kept.Find(604) && again != 0);
  service.Freed(address, again);

  // An image of a followed buffer keeps the memory followed after the buffer is released, until
  // its own last release.
  const auto imageBuffer = Object<cl_mem>(0x7800, 606);
  const auto image = Object<cl_mem>(0x7900, 607);
  Create(imageBuffer);
  Create(image);
  ImageDescArgument desc;
  desc.Value.buffer = imageBuffer.Value;
  desc.MemObjectKey = 606;
  HoldParent(image, desc);
  kept.Created(606, {imageBuffer.Value, address, memory.size(),
                     service.AllocatedForMemObject(address, memory.size(), 606), std::nullopt});
  kept.Derived(607, 606, 0);
  ReleaseHandle(imageBuffer);
  memory[PAGE + 2] = 5;
  const auto written = service.CaptureAt(address, true);
  Check("what the host writes after the buffer of an image is released is recorded",
        Regions(written) == Spans{{PAGE, PAGE}} && written[0].MemObject == 606);
  ReleaseHandle(image);
  const uint64_t afterImage = service.AllocatedForMemObject(address, memory.size(), 608);
  Check("the last release of the image forgets the memory",
        !kept.Find(606) && !kept.Find(607) && afterImage != 0);
  service.Freed(address, afterImage);
}

// With host writes only, the memory of a memory object has no copy, which the limit of 0 bytes
// would refuse: what the host wrote after a sync point is recorded by whole pages. Memory of over
// 1024 pages is hashed on all cores.
void TestUsmMemoryOfMemObjectsByPages() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  constexpr size_t PAGES = 1100;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  usm.SetHostWritesOnly(true, 0);
  std::vector<uint8_t> memory(PAGES * PAGE + 20);
  const uint64_t address = AddressOf(memory);
  const uint64_t id = usm.AllocatedForMemObject(address, memory.size(), 40);
  usm.SetKernelArg(5, 0, address);
  memory[700 * PAGE + 3] = 1;
  memory[PAGES * PAGE + 19] = 1;
  Check("the pages of a large memory of a memory object are hashed",
        Regions(usm.CaptureKernel(5, true)) == Spans{{700 * PAGE, PAGE}, {PAGES * PAGE, 20}});

  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  std::fill_n(&memory[100], 8, uint8_t{0xAA});
  memory[PAGES * PAGE + 4] = 0xBB;
  driver.Ended[1000] = true;
  usm.Waited();
  memory[200] = 2;
  const auto updates = usm.CaptureKernel(5, true);
  Check("what the host wrote to the memory of a memory object is recorded by pages, uncopied",
        Regions(updates) == Spans{{0, PAGE}} && updates[0].Regions[0].Data[100] == 0xAA &&
            updates[0].Regions[0].Data[200] == 2 && !usm.Failure());
  usm.Freed(address, id);
}

// An update of the memory of a memory object takes the keys of all its commands in one request,
// two for each region, so that no other thread takes keys between them. A command that writes
// through a pointer into the memory, such as a read into it, writes it as the host does, so the
// next capture point records what it wrote.
void TestUsmMemoryOfMemObjectsKeysAndPointerWrites() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(4 * PAGE);
  const uint64_t address = AddressOf(memory);
  const uint64_t id = usm.AllocatedForMemObject(address, memory.size(), 40);
  memory[1] = 1;
  memory[2 * PAGE + 1] = 1;
  const uint64_t first = driver.NextKey;
  driver.KeyRequests.clear();
  const auto updates = usm.CaptureAt(address, true);
  Check("an update of the memory of a memory object takes the keys of all its commands at once",
        Regions(updates) == Spans{{0, PAGE}, {2 * PAGE, PAGE}} && updates[0].Key == first &&
            updates[0].MoreKeys ==
                std::vector<uint64_t>{first + 1, first + 2, first + 3, first + 4} &&
            driver.KeyRequests == std::vector<uint64_t>{5});

  memory[PAGE + 7] = 2;
  usm.WrittenAt(AddressOf(memory, PAGE), Queue(1), 11, nullptr, true);
  usm.WrittenAt(AddressOf(memory, PAGE), Queue(1), 11, nullptr, false);
  Check("what a command wrote through a pointer into the memory is recorded by the next capture "
        "point",
        Regions(usm.CaptureAt(address, true)) == Spans{{PAGE, PAGE}});

  usm.WrittenAt(address, Queue(1), 11, nullptr, false, true);
  memory[3] = 3;
  Check("a command that writes the object holds back the capture points",
        usm.CaptureAt(address, true).empty());
  usm.Freed(address, id);
}

// What a command wrote through a pointer into the memory of a memory object, read from other
// memory, would be taken for what a writer of the object wrote by the sync point of the writer,
// with host writes only or not, so the sync point keeps the hashes and the next capture point
// records the changed pages, or the recording stops if the command did not block; unless a
// capture point recorded it before, or the command read the same memory, as a read of the object
// into its own memory does.
void TestUsmMemoryOfMemObjectsPointerWritesAfterWriters() {
  constexpr size_t PAGE = UsmMemoryService::PAGE_SIZE;
  std::vector<uint8_t> memory(2 * PAGE);
  std::vector<uint8_t> other(PAGE);
  const uint64_t address = AddressOf(memory);
  for (const bool hostWritesOnly : {true, false}) {
    FakeUsmDriver driver;
    UsmMemoryService usm(driver.Get());
    usm.SetHostWritesOnly(hostWritesOnly, 0);
    std::fill(memory.begin(), memory.end(), uint8_t{0});
    const uint64_t id = usm.AllocatedForMemObject(address, memory.size(), 40);
    usm.SetKernelArg(5, 0, address);

    usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
    memory[3] = 1;
    usm.WrittenThroughPointer(AddressOf(memory, 3), address, true);
    driver.Ended[1000] = true;
    usm.Waited();
    Check("a read of a memory object into its own memory after its writer records nothing",
          usm.CaptureKernel(5, true).empty() && !usm.Failure());

    memory[PAGE + 2] = 2;
    usm.WrittenThroughPointer(AddressOf(memory, PAGE), AddressOf(other), true);
    const auto captured = usm.CaptureKernel(5, true);
    usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
    memory[4] = 4;
    driver.Ended[1001] = true;
    usm.Waited();
    Check("a pointer write a capture point recorded before the writer is kept",
          Regions(captured) == Spans{{PAGE, PAGE}} && usm.CaptureKernel(5, true).empty() &&
              !usm.Failure());

    usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
    memory[5] = 5;
    memory[PAGE + 3] = 3;
    usm.WrittenThroughPointer(AddressOf(memory, PAGE), AddressOf(other), true);
    driver.Ended[1002] = true;
    usm.Waited();
    Check("after a pointer write the sync point of a writer keeps the hashes, and the next "
          "capture point records the pages the writer and the command changed",
          Regions(usm.CaptureKernel(5, true)) == Spans{{0, 2 * PAGE}} && !usm.Failure() &&
              usm.CaptureKernel(5, true).empty());

    usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
    memory[6] = 6;
    memory[PAGE + 4] = 4;
    usm.WrittenThroughPointer(AddressOf(memory, PAGE), AddressOf(other), true);
    driver.Ended[1003] = true;
    Check("a capture point that finds the writer ended records the pages after a pointer write",
          Regions(usm.CaptureKernel(5, true)) == Spans{{0, 2 * PAGE}} && !usm.Failure());

    usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
    memory[7] = 7;
    memory[PAGE + 5] = 5;
    usm.WrittenThroughPointer(AddressOf(memory, PAGE), AddressOf(other), false);
    driver.Ended[1004] = true;
    usm.Waited();
    const auto failure = usm.Failure();
    Check("a pointer write of a command that did not block, which the sync point of a writer "
          "would take for the writer's, stops the recording",
          failure && failure->find("does not block") != std::string::npos &&
              failure->find("memory object O40") != std::string::npos);
    usm.Freed(address, id);
  }
}

// The driver may call a callback of the application, which may call OpenCL, during any call:
// another thread takes the lock of the service in each.
void TestUsmDriverCallsWithoutTheLock() {
  FakeUsmDriver driver;
  UsmMemoryService usm(driver.Get());
  std::vector<uint8_t> memory(64);
  const uint64_t address = AddressOf(memory);
  usm.Allocated(address, memory.size(), false);
  usm.SetKernelArg(5, 0, address);
  size_t calls = 0;
  size_t locked = 0;
  std::vector<std::future<void>> probes;
  driver.OnCall = [&] {
    ++calls;
    probes.push_back(std::async(std::launch::async, [&usm, address] { usm.Contains(address); }));
    if (probes.back().wait_for(std::chrono::seconds(5)) != std::future_status::ready) {
      ++locked;
    }
  };
  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  usm.WrittenByKernel(5, Queue(1), 11, nullptr, false);
  usm.WrittenByKernel(5, Queue(2), 12, Event(80), false);
  driver.Queues[81] = 1;
  usm.CallbackSet(Event(81));
  driver.Ended[1001] = true;
  usm.Waited();
  usm.Freed(address);
  driver.OnCall = nullptr;
  for (auto& probe : probes) {
    probe.wait();
  }
  // Two markers, the release of the first, a retain, the queue of an event, two queries of
  // whether a command ended, and the releases of the second marker and of the event.
  Check("the service calls the driver without its lock", calls == 9 && locked == 0);
  Check("the service releases the events it held",
        driver.References[1000] == 0 && driver.References[1001] == 0 && driver.References[80] == 0);
}

} // namespace

} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  TestReferenceCounts();
  TestMappingEndsWithObject();
  TestObjectsWithoutKeys();
  TestSubBufferKeepsItsBuffer();
  TestHostPtrObjects();
  TestHostPtrFollowedObjects();
  TestCoveringImageWrites();
  TestSharedObjectFromThreads();
  TestRetainAndReleaseOnDifferentThreads();
  TestKernelArgKinds();
  TestKernelArgKindsOfKernels();
  TestWrittenCount();
  TestInteropContextProperties();
  TestProgramBinarySources();
  TestUsmPagesTheHostWrote();
  TestUsmDeviceWritesAreNotRecorded();
  TestStatusThatTellsEnd();
  TestUsmCallbackOfAnEvent();
  TestUsmReaders();
  TestUsmMemoryTheDriverProtects();
  TestUsmMemoryMovedBeforeItWasCaptured();
  TestUsmAllocationPublishedBeforeItIsFound();
  TestUsmReservedMemory();
  TestUsmSealsOnlyMemoryProtectedThroughoutTheRead();
  TestUsmMemoryBeingFreed();
  TestUsmAllocatedWhereAWrittenOneWas();
  TestUsmSyncPointOfReservedMemory(true);
  TestUsmSyncPointOfReservedMemory(false);
  TestUsmReservationsOfEachCall();
  TestUsmSourceOfACopyAfterASyncPoint(true);
  TestUsmSourceOfACopyAfterASyncPoint(false);
  TestUsmCallbackDuringADeviceRead();
  TestUsmCallbackOfAnotherThreadDuringADeviceRead();
  TestUsmCallbacksDuringDeviceReadsOfTwoThreads();
  TestUsmDeviceReadInACallbackOfADeviceRead();
  TestUsmCallbackOfAReleaseBeforeARead();
  TestUsmDeviceReadsInACallbackOfAnEvent();
  TestUsmHostWritesOnly(true);
  TestUsmHostWritesOnly(false);
  TestUsmChangedBytes();
  TestUsmReusedAddresses(true);
  TestUsmReusedAddresses(false);
  TestUsmReusedAddressesInSealedMemory();
  TestUsmCopiesFailClearly();
  TestUsmMissedFaultsWithoutCopies();
  TestApplicationCallbacks();
  TestUsmHostWriteInACallbackOfADeviceRead();
  TestUsmMissedFaultKeepsItsCopy();
#ifdef _WIN32
  TestUsmReadsWithoutTheLock();
  TestUsmReserveWaitsForReads();
#endif
  TestUsmReachOfKernels();
  TestUsmEventsInTheStream();
  TestUsmFreeOfAnotherAllocation();
  TestUsmMemoryOfMemObjects();
  TestUsmMemoryOfMemObjectsByPages();
  TestUsmMemoryOfMemObjectsKeysAndPointerWrites();
  TestUsmMemoryOfMemObjectsPointerWritesAfterWriters();
  TestUsmDriverCallsWithoutTheLock();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All recorder service tests passed" << std::endl;
  return 0;
}
