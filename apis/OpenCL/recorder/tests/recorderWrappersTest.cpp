// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "clDispatchAuto.h"
#include "configurator.h"
#include "externalHandleService.h"
#include "handleArgumentUpdaters.h"
#include "includeDirectories.h"
#include "log.h"
#include "recorderWrappers.h"

#include <plog/Init.h>

#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <limits>
#include <string>

// Calls wrappers of the recorder with fake functions of a driver in the dispatch table and the
// trace on, so that the wrappers capture the commands without a stream. A failure in a wrapper
// ends the process, as it does in an application.

namespace gits::opencl {

namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

// The warnings the recorder logged.
class Warnings : public plog::IAppender {
public:
  void write(const plog::Record& record) override {
    if (record.getSeverity() == plog::warning) {
      m_Text += plog::util::toNarrow(record.getMessage(), 0) + "\n";
    }
  }
  bool Logged(const std::string& text) const {
    return m_Text.find(text) != std::string::npos;
  }

private:
  std::string m_Text;
};

Warnings g_Warnings;

// Of -I optional -I fallback, where optional does not exist, the stream holds optional as an
// empty directory, so that a replay does not read headers of a directory created at that path
// since. A path to a file names no directory.
void TestMissingIncludeDirectoryIsHeldEmpty() {
  namespace fs = std::filesystem;
  const fs::path root = fs::temp_directory_path() / "OpenCL_recorder_wrappers_test_includes";
  fs::remove_all(root);
  fs::create_directories(root / "fallback");
  std::ofstream(root / "fallback" / "foo.h") << "#define FOO 7\n";
  std::ofstream(root / "file.h") << "\n";
  const std::string text = "-I \"" + (root / "optional").generic_string() + "\" -I \"" +
                           (root / "fallback").generic_string() + "\" -I \"" +
                           (root / "file.h").generic_string() + "\"";
  BuildOptionsArgument options(text.c_str());
  HoldIncludeDirectories("clBuildProgram", options);
  fs::remove_all(root);
  Check("each directory the options name has an element", options.Directories.size() == 3);
  if (options.Directories.size() != 3) {
    return;
  }
  Check("a missing directory is held without files",
        options.Directories[0].HasValue && options.Directories[0].Files.empty());
  Check("an existing directory is held with its files",
        options.Directories[1].HasValue && options.Directories[1].Files.size() == 1 &&
            options.Directories[1].Files[0].Name == "foo.h");
  Check("a file is not held", !options.Directories[2].HasValue);
}

constexpr size_t HUGE_SIZE = std::numeric_limits<size_t>::max() / 2;
const auto CONTEXT = reinterpret_cast<cl_context>(uintptr_t{0x1000});
const auto QUEUE = reinterpret_cast<cl_command_queue>(uintptr_t{0x2000});
const auto BUFFER = reinterpret_cast<cl_mem>(uintptr_t{0x3000});

// The calls the fake driver got, and what it returns: an error, or CL_SUCCESS with a new image.
unsigned g_Calls = 0;
cl_int g_Result = CL_INVALID_HOST_PTR;

cl_mem CL_API_CALL FakeCreateImage(
    cl_context, cl_mem_flags, const cl_image_format*, const cl_image_desc*, void*, cl_int* error) {
  ++g_Calls;
  *error = g_Result;
  return g_Result == CL_SUCCESS ? reinterpret_cast<cl_mem>(uintptr_t{0x4000} + g_Calls) : nullptr;
}

cl_mem CL_API_CALL FakeCreateImageWithProperties(cl_context,
                                                 const cl_mem_properties*,
                                                 cl_mem_flags,
                                                 const cl_image_format*,
                                                 const cl_image_desc*,
                                                 void* hostPtr,
                                                 cl_int* error) {
  return FakeCreateImage(nullptr, 0, nullptr, nullptr, hostPtr, error);
}

cl_mem CL_API_CALL FakeCreateImage2D(cl_context,
                                     cl_mem_flags,
                                     const cl_image_format*,
                                     size_t,
                                     size_t,
                                     size_t,
                                     void* hostPtr,
                                     cl_int* error) {
  return FakeCreateImage(nullptr, 0, nullptr, nullptr, hostPtr, error);
}

cl_mem CL_API_CALL FakeCreateImage3D(cl_context,
                                     cl_mem_flags,
                                     const cl_image_format*,
                                     size_t,
                                     size_t,
                                     size_t,
                                     size_t,
                                     size_t,
                                     void* hostPtr,
                                     cl_int* error) {
  return FakeCreateImage(nullptr, 0, nullptr, nullptr, hostPtr, error);
}

cl_int CL_API_CALL FakeEnqueueWriteBufferRect(cl_command_queue,
                                              cl_mem,
                                              cl_bool,
                                              const size_t*,
                                              const size_t*,
                                              const size_t*,
                                              size_t,
                                              size_t,
                                              size_t,
                                              size_t,
                                              const void*,
                                              cl_uint,
                                              const cl_event*,
                                              cl_event*) {
  ++g_Calls;
  return g_Result == CL_INVALID_HOST_PTR ? CL_INVALID_VALUE : g_Result;
}

// The recorder asks about memory of the host in the context of the command, and gets no
// answer.
cl_int CL_API_CALL FakeGetContextInfo(cl_context, cl_context_info, size_t, void*, size_t*) {
  return CL_INVALID_CONTEXT;
}

cl_int CL_API_CALL
FakeGetCommandQueueInfo(cl_command_queue, cl_command_queue_info, size_t, void*, size_t*) {
  return CL_INVALID_COMMAND_QUEUE;
}

// The allocations of shared virtual memory the fake driver made, each at an address of its own.
unsigned g_SvmAllocations = 0;
uint8_t g_SvmMemory[64];

void* CL_API_CALL FakeSvmAlloc(cl_context, cl_svm_mem_flags, size_t, cl_uint) {
  return g_SvmMemory + 16 * g_SvmAllocations++;
}

template <typename Function>
Function Wrapper(const char* name) {
  return reinterpret_cast<Function>(FindRecorderWrapper(name));
}

// Creates an image of a size that does not fit into memory through each of the commands, with
// `flags` and `hostPtr`; returns whether each reached the driver and returned what it did.
bool CreateHugeImages(cl_mem_flags flags, void* hostPtr) {
  const cl_image_format format{CL_RGBA, CL_UNORM_INT8};
  cl_image_desc desc{};
  desc.image_type = CL_MEM_OBJECT_IMAGE2D;
  desc.image_width = HUGE_SIZE;
  desc.image_height = HUGE_SIZE;
  g_Calls = 0;
  bool returned = true;
  auto check = [&](cl_mem image, cl_int error) {
    returned = returned && error == g_Result && (image != nullptr) == (g_Result == CL_SUCCESS);
  };
  cl_int error = CL_SUCCESS;
  cl_mem image = Wrapper<decltype(&::clCreateImage)>("clCreateImage")(CONTEXT, flags, &format,
                                                                      &desc, hostPtr, &error);
  check(image, error);
  image = Wrapper<decltype(&::clCreateImageWithProperties)>("clCreateImageWithProperties")(
      CONTEXT, nullptr, flags, &format, &desc, hostPtr, &error);
  check(image, error);
  image = Wrapper<decltype(&::clCreateImage2D)>("clCreateImage2D")(
      CONTEXT, flags, &format, HUGE_SIZE, HUGE_SIZE, 0, hostPtr, &error);
  check(image, error);
  image = Wrapper<decltype(&::clCreateImage3D)>("clCreateImage3D")(
      CONTEXT, flags, &format, HUGE_SIZE, HUGE_SIZE, HUGE_SIZE, 0, 0, hostPtr, &error);
  check(image, error);
  // Intel's driver takes the flags among the properties too.
  const cl_mem_properties_intel properties[] = {CL_MEM_FLAGS, flags, 0};
  image = Wrapper<decltype(&::clCreateImageWithPropertiesINTEL)>(
      "clCreateImageWithPropertiesINTEL")(CONTEXT, properties, 0, &format, &desc, hostPtr, &error);
  check(image, error);
  return returned && g_Calls == 5;
}

// Writes a rectangle whose host memory starts beyond what fits into memory.
cl_int WriteHugeRectangle(const void* hostPtr) {
  g_Calls = 0;
  const size_t origin[3]{};
  const size_t hostOrigin[3]{std::numeric_limits<size_t>::max(), 0, 0};
  const size_t region[3]{1, 1, 1};
  return Wrapper<decltype(&::clEnqueueWriteBufferRect)>("clEnqueueWriteBufferRect")(
      QUEUE, BUFFER, CL_FALSE, origin, hostOrigin, region, 0, 0, 0, 0, hostPtr, 0, nullptr,
      nullptr);
}

void InstallFakes() {
  g_DispatchTable.clCreateImage.store(&FakeCreateImage);
  g_DispatchTable.clCreateImageWithProperties.store(&FakeCreateImageWithProperties);
  g_DispatchTable.clCreateImageWithPropertiesINTEL.store(&FakeCreateImageWithProperties);
  g_DispatchTable.clCreateImage2D.store(&FakeCreateImage2D);
  g_DispatchTable.clCreateImage3D.store(&FakeCreateImage3D);
  g_DispatchTable.clEnqueueWriteBufferRect.store(&FakeEnqueueWriteBufferRect);
  g_DispatchTable.clGetContextInfo.store(&FakeGetContextInfo);
  g_DispatchTable.clGetCommandQueueInfo.store(&FakeGetCommandQueueInfo);
  g_DispatchTable.clSVMAlloc.store(&FakeSvmAlloc);
}

// Memory the application does not give, with dimensions whose size does not fit into memory:
// the driver reports the error.
void TestImagesWithoutMemoryReachTheDriver() {
  g_Result = CL_INVALID_HOST_PTR;
  for (const cl_mem_flags flags : {CL_MEM_COPY_HOST_PTR, CL_MEM_USE_HOST_PTR}) {
    Check("images without memory reach the driver", CreateHugeImages(flags, nullptr));
  }
}

void TestRectangleWithoutMemoryReachesTheDriver() {
  g_Result = CL_INVALID_HOST_PTR;
  Check("clEnqueueWriteBufferRect without memory reaches the driver",
        WriteHugeRectangle(nullptr) == CL_INVALID_VALUE && g_Calls == 1);
}

// Memory whose size the recorder cannot count is not copied: the driver reports the error, and
// only a command the driver took anyway is refused, which without a stream logs a warning.
void TestMemoryOfUncountedSizeReachesTheDriver() {
  uint8_t memory[16]{};
  g_Result = CL_INVALID_IMAGE_SIZE;
  for (const cl_mem_flags flags : {CL_MEM_COPY_HOST_PTR, CL_MEM_USE_HOST_PTR}) {
    Check("images of an uncounted size reach the driver", CreateHugeImages(flags, memory));
  }
  Check("clEnqueueWriteBufferRect of an uncounted size reaches the driver",
        WriteHugeRectangle(memory) == CL_INVALID_IMAGE_SIZE && g_Calls == 1);
  Check("a command the driver refused is not refused",
        !g_Warnings.Logged("the OpenCL recorder cannot count"));
  g_Result = CL_SUCCESS;
  Check("images of an uncounted size the driver created reach it",
        CreateHugeImages(CL_MEM_COPY_HOST_PTR, memory));
  Check("clEnqueueWriteBufferRect of an uncounted size the driver took reaches it",
        WriteHugeRectangle(memory) == CL_SUCCESS && g_Calls == 1);
  for (const char* command :
       {"clCreateImage", "clCreateImageWithProperties", "clCreateImage2D", "clCreateImage3D"}) {
    Check(command, g_Warnings.Logged(std::string(command) +
                                     " succeeded, but the OpenCL "
                                     "recorder cannot count the bytes it read through host_ptr"));
  }
  Check("clCreateImageWithPropertiesINTEL with the flags among the properties is refused",
        g_Warnings.Logged("clCreateImageWithPropertiesINTEL succeeded, but the OpenCL recorder "
                          "cannot count the bytes it read through hostPtr"));
  Check("clEnqueueWriteBufferRect is refused",
        g_Warnings.Logged("clEnqueueWriteBufferRect succeeded, but the OpenCL recorder cannot "
                          "count the bytes it read through ptr"));
}

// Fine-grained shared virtual memory is kept as shared memory of USM. With atomics the host may
// write it while a kernel uses it, which OpenCL.Recorder.UsmHostWritesOnly, on by default,
// refuses; without a stream, that logs a warning.
void TestFineGrainedSvmAllocation() {
  const auto allocate = Wrapper<decltype(&::clSVMAlloc)>("clSVMAlloc");
  const cl_svm_mem_flags fine = CL_MEM_READ_WRITE | CL_MEM_SVM_FINE_GRAIN_BUFFER;
  Check("fine-grained SVM reaches the driver",
        allocate(CONTEXT, fine, 16, 0) == g_SvmMemory && g_SvmAllocations == 1);
  Check("fine-grained SVM without atomics is not refused",
        !g_Warnings.Logged("CL_MEM_SVM_ATOMICS"));
  Check("fine-grained SVM with atomics reaches the driver",
        allocate(CONTEXT, fine | CL_MEM_SVM_ATOMICS, 16, 0) == g_SvmMemory + 16 &&
            g_SvmAllocations == 2);
  Check("fine-grained SVM with atomics is refused",
        g_Warnings.Logged("clSVMAlloc asks for fine-grained shared virtual memory with atomics "
                          "(CL_MEM_SVM_ATOMICS)") &&
            g_Warnings.Logged("No stream is recorded, so clSVMAlloc is given to the trace"));
}

// The objects of each API count their keys from 1, so the last release of an OpenCL semaphore
// removes its exports and keeps those of a Vulkan semaphore of the same key.
void TestReleasedSemaphoreKeepsExportsOfOtherApis() {
  auto& service = stream::ExternalHandleService::Get();
  const auto vulkanSemaphore = stream::MakeObjectId(stream::VulkanObjectKind::Semaphore, 3);
  const uint64_t vulkanHandle = 0x7001;
  service.AddRecordedExport(vulkanSemaphore, 10, reinterpret_cast<void*>(vulkanHandle), false);
  HandleArgument<cl_semaphore_khr> semaphore(reinterpret_cast<cl_semaphore_khr>(0x40));
  semaphore.Key = 3;
  void* openclHandle = reinterpret_cast<void*>(uintptr_t{0x7002});
  RecordExportedHandle(semaphore, CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT_KHR,
                       ExportedHandleArgument(&openclHandle, sizeof(openclHandle)), 11);
  Check("an export of OpenCL is found by its command", RecordedExportKey(0x7002, 12) == 11);
  ExportedHandlesReleased(3);
  Check("the release of the semaphore removes its exports", RecordedExportKey(0x7002, 13) == 0);
  Check("the release of the semaphore keeps the exports of Vulkan",
        RecordedExportKey(vulkanHandle, 13) == 10);
  service.RemoveRecordedExports(vulkanSemaphore);
}

} // namespace

} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  plog::init(plog::warning, &g_Warnings);
  auto& config = gits::Configurator::GetMutable().common;
  config.recorder.enabled = false;
  config.shared.trace.enabled = true;
  config.player.outputTracePath =
      std::filesystem::temp_directory_path() / "OpenCL_recorder_wrappers_test";
  InstallFakes();
  TestMissingIncludeDirectoryIsHeldEmpty();
  TestImagesWithoutMemoryReachTheDriver();
  TestRectangleWithoutMemoryReachesTheDriver();
  TestMemoryOfUncountedSizeReachesTheDriver();
  TestFineGrainedSvmAllocation();
  TestReleasedSemaphoreKeepsExportsOfOtherApis();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All recorder wrapper tests passed" << std::endl;
  return 0;
}
