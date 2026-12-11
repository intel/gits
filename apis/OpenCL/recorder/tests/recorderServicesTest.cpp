// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "handleArgumentUpdaters.h"
#include "handleMapService.h"
#include "kernelArgKindService.h"
#include "programBinaryService.h"
#include "referenceCountService.h"

#include <atomic>
#include <cstdint>
#include <iostream>
#include <string>
#include <string_view>
#include <thread>
#include <vector>

// Tests what the recorder keeps about the objects of an application, without an OpenCL
// driver and without a stream: the reference counts, the removal of the mapping of a handle
// with its object, what a kernel argument takes, the number of elements a command wrote,
// and the program a binary came from. The handles are made-up addresses; nothing reads
// through them.

namespace gits::opencl {

namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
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

} // namespace

} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  TestReferenceCounts();
  TestMappingEndsWithObject();
  TestSubBufferKeepsItsBuffer();
  TestSharedObjectFromThreads();
  TestRetainAndReleaseOnDifferentThreads();
  TestKernelArgKinds();
  TestKernelArgKindsOfKernels();
  TestWrittenCount();
  TestInteropContextProperties();
  TestProgramBinarySources();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All recorder service tests passed" << std::endl;
  return 0;
}
