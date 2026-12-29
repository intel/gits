// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "applicationCallback.h"
#include "captureManager.h"
#include "clDispatchAuto.h"
#include "configurator.h"
#include "externalHandleService.h"
#include "handleArgumentUpdaters.h"
#include "hostPtrMemoryCapture.h"
#include "hostPtrObjectService.h"
#include "includeDirectories.h"
#include "log.h"
#include "recorderWrappers.h"
#include "usmMemoryCapture.h"
#include "usmMemoryService.h"

#include <catch2/catch_test_macros.hpp>

#include <plog/Init.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <string>
#include <utility>
#include <vector>

// Calls wrappers of the recorder with fake functions of a driver in the dispatch table and the
// trace on, so that the wrappers capture the commands without a stream. A failure in a wrapper
// ends the process, as it does in an application.

namespace gits::opencl {

namespace {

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
  UNSCOPED_INFO("each directory the options name has an element");
  CHECK(options.Directories.size() == 3);
  if (options.Directories.size() != 3) {
    return;
  }
  UNSCOPED_INFO("a missing directory is held without files");
  CHECK((options.Directories[0].HasValue && options.Directories[0].Files.empty()));
  UNSCOPED_INFO("an existing directory is held with its files");
  CHECK((options.Directories[1].HasValue && options.Directories[1].Files.size() == 1 &&
         options.Directories[1].Files[0].Name == "foo.h"));
  UNSCOPED_INFO("a file is not held");
  CHECK(!options.Directories[2].HasValue);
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

// The queue of the application whose commands use a memory object created with
// CL_MEM_USE_HOST_PTR, the queue the recorder creates, the object, and the copy the recorder
// makes of an object the host may not read.
const auto DEVICE = reinterpret_cast<cl_device_id>(uintptr_t{0x1100});
const auto APP_QUEUE = reinterpret_cast<cl_command_queue>(uintptr_t{0x2100});
const auto OWN_QUEUE = reinterpret_cast<cl_command_queue>(uintptr_t{0x2200});
const auto OTHER_CONTEXT = reinterpret_cast<cl_context>(uintptr_t{0x1200});
const auto OTHER_QUEUE = reinterpret_cast<cl_command_queue>(uintptr_t{0x2300});
const auto OBJECT = reinterpret_cast<cl_mem>(uintptr_t{0x5000});
const auto OBJECT_COPY = reinterpret_cast<cl_mem>(uintptr_t{0x5100});
// An object of a context where only some devices share memory with the host, and a kernel with
// an argument set to it, both of CONTEXT.
const auto MIXED_OBJECT = reinterpret_cast<cl_mem>(uintptr_t{0x5200});
const auto KERNEL = reinterpret_cast<cl_kernel>(uintptr_t{0x6000});
cl_mem_flags g_ObjectFlags = CL_MEM_USE_HOST_PTR;
uint8_t g_DeviceView[8192];
uint8_t g_CopyView[8192];
std::vector<cl_command_queue> g_ReadQueues;
std::vector<cl_mem> g_ReadObjects;
// The reads during which a callback of the application calling OpenCL on the thread would have
// been taken for a command of an update.
unsigned g_ReadsMarkedAsUpdate = 0;
unsigned g_QueuesCreated = 0;
unsigned g_QueuesReleased = 0;
unsigned g_CopiesCreated = 0;
unsigned g_CopiesReleased = 0;

cl_int CL_API_CALL FakeGetCommandQueueInfo(
    cl_command_queue queue, cl_command_queue_info name, size_t size, void* value, size_t*) {
  if (queue == OTHER_QUEUE && name == CL_QUEUE_CONTEXT && size == sizeof(cl_context)) {
    *static_cast<cl_context*>(value) = OTHER_CONTEXT;
    return CL_SUCCESS;
  }
  if (queue != APP_QUEUE) {
    return CL_INVALID_COMMAND_QUEUE;
  }
  if (name == CL_QUEUE_CONTEXT && size == sizeof(cl_context)) {
    *static_cast<cl_context*>(value) = CONTEXT;
  } else if (name == CL_QUEUE_DEVICE && size == sizeof(cl_device_id)) {
    *static_cast<cl_device_id*>(value) = DEVICE;
  } else if (name == CL_QUEUE_PROPERTIES && size == sizeof(cl_command_queue_properties)) {
    *static_cast<cl_command_queue_properties*>(value) = 0;
  } else {
    return CL_INVALID_VALUE;
  }
  return CL_SUCCESS;
}

cl_command_queue CL_API_CALL FakeCreateCommandQueue(cl_context context,
                                                    cl_device_id device,
                                                    cl_command_queue_properties,
                                                    cl_int* error) {
  *error = context == CONTEXT && device == DEVICE ? CL_SUCCESS : CL_INVALID_VALUE;
  g_QueuesCreated += *error == CL_SUCCESS ? 1 : 0;
  return *error == CL_SUCCESS ? OWN_QUEUE : nullptr;
}

cl_int CL_API_CALL FakeReleaseCommandQueue(cl_command_queue queue) {
  g_QueuesReleased += queue == OWN_QUEUE ? 1 : 0;
  return CL_SUCCESS;
}

cl_int CL_API_CALL
FakeGetMemObjectInfo(cl_mem object, cl_mem_info name, size_t size, void* value, size_t*) {
  if ((object == OBJECT || object == MIXED_OBJECT) && name == CL_MEM_CONTEXT &&
      size == sizeof(cl_context)) {
    *static_cast<cl_context*>(value) = CONTEXT;
    return CL_SUCCESS;
  }
  if (object != OBJECT || name != CL_MEM_FLAGS || size != sizeof(cl_mem_flags)) {
    return CL_INVALID_VALUE;
  }
  *static_cast<cl_mem_flags*>(value) = g_ObjectFlags;
  return CL_SUCCESS;
}

cl_int CL_API_CALL
FakeGetKernelInfo(cl_kernel kernel, cl_kernel_info name, size_t size, void* value, size_t*) {
  if (kernel != KERNEL || name != CL_KERNEL_CONTEXT || size != sizeof(cl_context)) {
    return CL_INVALID_VALUE;
  }
  *static_cast<cl_context*>(value) = CONTEXT;
  return CL_SUCCESS;
}

cl_mem CL_API_CALL FakeCreateBuffer(cl_context, cl_mem_flags, size_t, void*, cl_int* error) {
  ++g_CopiesCreated;
  *error = CL_SUCCESS;
  return OBJECT_COPY;
}

cl_int CL_API_CALL FakeReleaseMemObject(cl_mem object) {
  g_CopiesReleased += object == OBJECT_COPY ? 1 : 0;
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeEnqueueCopyBuffer(cl_command_queue,
                                         cl_mem source,
                                         cl_mem destination,
                                         size_t sourceOffset,
                                         size_t destinationOffset,
                                         size_t size,
                                         cl_uint,
                                         const cl_event*,
                                         cl_event*) {
  if (source != OBJECT || destination != OBJECT_COPY) {
    return CL_INVALID_MEM_OBJECT;
  }
  std::memcpy(g_CopyView + destinationOffset, g_DeviceView + sourceOffset, size);
  return CL_SUCCESS;
}

// The device holds g_DeviceView in OBJECT. Reading an object the host may not read fails.
cl_int CL_API_CALL FakeEnqueueReadBuffer(cl_command_queue queue,
                                         cl_mem object,
                                         cl_bool,
                                         size_t offset,
                                         size_t size,
                                         void* destination,
                                         cl_uint,
                                         const cl_event*,
                                         cl_event*) {
  g_ReadQueues.push_back(queue);
  g_ReadObjects.push_back(object);
  g_ReadsMarkedAsUpdate += RecordsMemObjectUpdate() ? 1 : 0;
  if (object == OBJECT && (g_ObjectFlags & CL_MEM_HOST_WRITE_ONLY) != 0) {
    return CL_INVALID_OPERATION;
  }
  std::memcpy(destination, (object == OBJECT ? g_DeviceView : g_CopyView) + offset, size);
  return CL_SUCCESS;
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
  g_DispatchTable.clCreateCommandQueue.store(&FakeCreateCommandQueue);
  g_DispatchTable.clReleaseCommandQueue.store(&FakeReleaseCommandQueue);
  g_DispatchTable.clGetMemObjectInfo.store(&FakeGetMemObjectInfo);
  g_DispatchTable.clGetKernelInfo.store(&FakeGetKernelInfo);
  g_DispatchTable.clCreateBuffer.store(&FakeCreateBuffer);
  g_DispatchTable.clReleaseMemObject.store(&FakeReleaseMemObject);
  g_DispatchTable.clEnqueueCopyBuffer.store(&FakeEnqueueCopyBuffer);
  g_DispatchTable.clEnqueueReadBuffer.store(&FakeEnqueueReadBuffer);
}

// Before the recorder records what the host wrote to the memory of a followed memory object, it
// reads each region of the object on a queue of its own, which waits for no command of the
// application, through a copy if the host may not read the object, and stops following the
// object if the device holds other bytes in any region. The update writes at the keys it took
// and takes no others; the host may not write an object with CL_MEM_HOST_READ_ONLY.
void TestMemObjectUpdateReadsOnItsOwnQueue() {
  static uint8_t host[8192];
  for (size_t i = 0; i < sizeof(host); ++i) {
    host[i] = static_cast<uint8_t>(i * 3);
  }
  std::memcpy(g_DeviceView, host, sizeof(host));
  const auto address = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(host));
  auto& objects = HostPtrObjectService::Get();
  auto& manager = CaptureManager::Get();
  objects.Created(701, {OBJECT, address, sizeof(host), 0, std::nullopt});
  const auto update = [&] {
    UsmMemoryService::Update update;
    update.Key = manager.CreateCommandKeys(5);
    update.MoreKeys = {update.Key + 1, update.Key + 2, update.Key + 3, update.Key + 4};
    update.Address = address;
    update.MemObject = 701;
    update.Regions.push_back({0, std::vector<uint8_t>(host, host + 4096)});
    update.Regions.push_back({4096, std::vector<uint8_t>(host + 4096, host + 8192)});
    return update;
  };

  auto taken = update();
  const uint64_t before = manager.CreateCommandKey();
  RecordMemObjectUpdate(std::move(taken), APP_QUEUE);
  UNSCOPED_INFO("the update takes no keys of its own");
  CHECK(manager.CreateCommandKey() == before + 1);
  UNSCOPED_INFO("each region is read on a queue of the recorder");
  CHECK(g_ReadQueues == std::vector<cl_command_queue>{OWN_QUEUE, OWN_QUEUE});
  UNSCOPED_INFO("which the recorder releases");
  CHECK((g_QueuesCreated == 1 && g_QueuesReleased == 1));
  UNSCOPED_INFO("an object whose device holds what the host wrote stays followed");
  CHECK((objects.Find(701) && objects.Find(701)->Followed));

  g_ObjectFlags = CL_MEM_USE_HOST_PTR | CL_MEM_HOST_READ_ONLY;
  RecordMemObjectUpdate(update(), APP_QUEUE);
  UNSCOPED_INFO("what the host wrote to an object it may not write is refused");
  CHECK(g_Warnings.Logged("The host wrote to the memory of the memory object O701, created with "
                          "CL_MEM_USE_HOST_PTR, without a command, and the device sees what it "
                          "wrote. The object has CL_MEM_HOST_READ_ONLY"));

  g_ReadQueues.clear();
  g_ReadObjects.clear();
  g_ObjectFlags = CL_MEM_USE_HOST_PTR | CL_MEM_HOST_WRITE_ONLY;
  RecordMemObjectUpdate(update(), APP_QUEUE);
  UNSCOPED_INFO("of an object the host may not read, a copy is read");
  CHECK((g_ReadObjects == std::vector<cl_mem>{OBJECT_COPY, OBJECT_COPY} &&
         g_ReadQueues == std::vector<cl_command_queue>{OWN_QUEUE, OWN_QUEUE}));
  UNSCOPED_INFO("the copies are released");
  CHECK((g_CopiesCreated == 2 && g_CopiesReleased == 2));
  UNSCOPED_INFO("it stays followed");
  CHECK(objects.Find(701)->Followed);

  g_ObjectFlags = CL_MEM_USE_HOST_PTR;
  g_DeviceView[5000] ^= 1;
  RecordMemObjectUpdate(update(), APP_QUEUE);
  UNSCOPED_INFO("an object whose device holds other bytes in a later region is no longer followed");
  CHECK((objects.Find(701) && !objects.Find(701)->Followed));
  UNSCOPED_INFO("with a warning");
  CHECK(g_Warnings.Logged("The device does not see what the host wrote to the "
                          "memory of the memory object O701"));
  UNSCOPED_INFO("every queue of the recorder is released");
  CHECK((g_QueuesCreated == 4 && g_QueuesReleased == 4));
  UNSCOPED_INFO("the reads of the recorder are no commands of an update");
  CHECK((g_ReadsMarkedAsUpdate == 0 && !RecordsMemObjectUpdate()));
  objects.Released(701);
}

// The updates of the memory of memory objects are written on a queue of the context of the
// command only: an enqueue on a queue of another context, or on no valid queue, fails.
void TestQueueOfContext() {
  UNSCOPED_INFO("a queue of the context");
  CHECK(QueueOfContext(APP_QUEUE, CONTEXT));
  UNSCOPED_INFO("not a queue of another context");
  CHECK(!QueueOfContext(OTHER_QUEUE, CONTEXT));
  UNSCOPED_INFO("not a queue the driver does not know");
  CHECK(!QueueOfContext(reinterpret_cast<cl_command_queue>(uintptr_t{0x2400}), CONTEXT));
  UNSCOPED_INFO("not without a queue or a context");
  CHECK((!QueueOfContext(nullptr, CONTEXT) && !QueueOfContext(APP_QUEUE, nullptr)));
}

// The memory of an object of a context where only some devices share memory with the host is
// checked once, by the first command that uses it. An enqueue on a queue of another context, or
// on no valid queue, fails without using it: it checks nothing, so the driver returns its error,
// and the next enqueue on a queue of the context checks the memory.
void TestHostPtrChecksOnlyOnQueuesOfTheContext() {
  static uint8_t host[64];
  auto& objects = HostPtrObjectService::Get();
  const auto address = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(host));
  HandleMapService::Get().SetKey(MIXED_OBJECT, 702);
  HandleMapService::Get().SetKey(KERNEL, 703);
  using Use = void (*)(const char*, cl_command_queue);
  const std::pair<const char*, Use> uses[] = {
      {"clEnqueueNDRangeKernel",
       [](const char* command, cl_command_queue queue) {
         CheckHostPtrOfKernel(command, queue, KERNEL);
       }},
      {"clEnqueueReadBuffer",
       [](const char* command, cl_command_queue queue) {
         CaptureHostPtrOf(command, queue, MIXED_OBJECT);
       }},
      {"clEnqueueUnmapMemObject", [](const char* command, cl_command_queue queue) {
         CheckHostPtrOf(command, queue, MIXED_OBJECT);
       }}};
  const cl_command_queue invalid[] = {
      OTHER_QUEUE, reinterpret_cast<cl_command_queue>(uintptr_t{0x2400}), nullptr};
  for (const auto& [command, use] : uses) {
    std::memset(host, 0, sizeof(host));
    objects.Created(702, address, sizeof(host), HostPtrObjectService::Hash(host, sizeof(host)));
    objects.SetKernelArg(703, 0, 702);
    host[1] = 1;
    const std::string refused = std::string(command) +
                                " uses a memory object created with CL_MEM_USE_HOST_PTR whose "
                                "memory the host wrote";
    for (const cl_command_queue queue : invalid) {
      use(command, queue);
    }
    UNSCOPED_INFO("an enqueue on no queue of the context of the object checks nothing");
    CHECK(!g_Warnings.Logged(refused));
    use(command, APP_QUEUE);
    UNSCOPED_INFO("the next enqueue on a queue of the context checks the memory");
    CHECK(g_Warnings.Logged(refused));
  }
  objects.Released(702);
}

// Memory the application does not give, with dimensions whose size does not fit into memory:
// the driver reports the error.
void TestImagesWithoutMemoryReachTheDriver() {
  g_Result = CL_INVALID_HOST_PTR;
  for (const cl_mem_flags flags : {CL_MEM_COPY_HOST_PTR, CL_MEM_USE_HOST_PTR}) {
    UNSCOPED_INFO("images without memory reach the driver");
    CHECK(CreateHugeImages(flags, nullptr));
  }
}

void TestRectangleWithoutMemoryReachesTheDriver() {
  g_Result = CL_INVALID_HOST_PTR;
  UNSCOPED_INFO("clEnqueueWriteBufferRect without memory reaches the driver");
  CHECK((WriteHugeRectangle(nullptr) == CL_INVALID_VALUE && g_Calls == 1));
}

// Memory whose size the recorder cannot count is not copied: the driver reports the error, and
// only a command the driver took anyway is refused, which without a stream logs a warning.
void TestMemoryOfUncountedSizeReachesTheDriver() {
  uint8_t memory[16]{};
  g_Result = CL_INVALID_IMAGE_SIZE;
  for (const cl_mem_flags flags : {CL_MEM_COPY_HOST_PTR, CL_MEM_USE_HOST_PTR}) {
    UNSCOPED_INFO("images of an uncounted size reach the driver");
    CHECK(CreateHugeImages(flags, memory));
  }
  UNSCOPED_INFO("clEnqueueWriteBufferRect of an uncounted size reaches the driver");
  CHECK((WriteHugeRectangle(memory) == CL_INVALID_IMAGE_SIZE && g_Calls == 1));
  UNSCOPED_INFO("a command the driver refused is not refused");
  CHECK(!g_Warnings.Logged("the OpenCL recorder cannot count"));
  g_Result = CL_SUCCESS;
  UNSCOPED_INFO("images of an uncounted size the driver created reach it");
  CHECK(CreateHugeImages(CL_MEM_COPY_HOST_PTR, memory));
  UNSCOPED_INFO("clEnqueueWriteBufferRect of an uncounted size the driver took reaches it");
  CHECK((WriteHugeRectangle(memory) == CL_SUCCESS && g_Calls == 1));
  for (const char* command :
       {"clCreateImage", "clCreateImageWithProperties", "clCreateImage2D", "clCreateImage3D"}) {
    UNSCOPED_INFO(command);
    CHECK(g_Warnings.Logged(std::string(command) +
                            " succeeded, but the OpenCL "
                            "recorder cannot count the bytes it read through host_ptr"));
  }
  UNSCOPED_INFO("clCreateImageWithPropertiesINTEL with the flags among the properties is refused");
  CHECK(g_Warnings.Logged("clCreateImageWithPropertiesINTEL succeeded, but the OpenCL recorder "
                          "cannot count the bytes it read through hostPtr"));
  UNSCOPED_INFO("clEnqueueWriteBufferRect is refused");
  CHECK(g_Warnings.Logged("clEnqueueWriteBufferRect succeeded, but the OpenCL recorder cannot "
                          "count the bytes it read through ptr"));
}

// Fine-grained shared virtual memory is kept as shared memory of USM. With atomics the host may
// write it while a kernel uses it, which OpenCL.Recorder.UsmHostWritesOnly, on by default,
// refuses; without a stream, that logs a warning.
void TestFineGrainedSvmAllocation() {
  const auto allocate = Wrapper<decltype(&::clSVMAlloc)>("clSVMAlloc");
  const cl_svm_mem_flags fine = CL_MEM_READ_WRITE | CL_MEM_SVM_FINE_GRAIN_BUFFER;
  UNSCOPED_INFO("fine-grained SVM reaches the driver");
  CHECK((allocate(CONTEXT, fine, 16, 0) == g_SvmMemory && g_SvmAllocations == 1));
  UNSCOPED_INFO("fine-grained SVM without atomics is not refused");
  CHECK(!g_Warnings.Logged("CL_MEM_SVM_ATOMICS"));
  UNSCOPED_INFO("fine-grained SVM with atomics reaches the driver");
  CHECK((allocate(CONTEXT, fine | CL_MEM_SVM_ATOMICS, 16, 0) == g_SvmMemory + 16 &&
         g_SvmAllocations == 2));
  UNSCOPED_INFO("fine-grained SVM with atomics is refused");
  CHECK((g_Warnings.Logged("clSVMAlloc asks for fine-grained shared virtual memory with atomics "
                           "(CL_MEM_SVM_ATOMICS)") &&
         g_Warnings.Logged("No stream is recorded, so clSVMAlloc is given to the trace")));
}

// The trace reads the keys of objects, so without a stream the objects of every type get keys.
void TestTraceGivesObjectsKeys() {
  auto& manager = CaptureManager::Get();
  UNSCOPED_INFO("the trace reads keys");
  CHECK((std::ranges::any_of(manager.GetPreLayers(), &Layer::UsesHandleKeys) ||
         std::ranges::any_of(manager.GetPostLayers(), &Layer::UsesHandleKeys)));
  UNSCOPED_INFO("so the manager maps handles");
  CHECK(manager.MapsHandles());
  const auto queue = reinterpret_cast<cl_command_queue>(uintptr_t{0x8000});
  const auto memObject = reinterpret_cast<cl_mem>(uintptr_t{0x8100});
  HandleArgument<cl_command_queue> createdQueue(queue);
  UpdateOutputHandle(manager, createdQueue);
  HandleArgument<cl_mem> createdObject(memObject);
  UpdateOutputHandle(manager, createdObject);
  UNSCOPED_INFO("a created queue and memory object get keys");
  CHECK((createdQueue.Key != 0 && HandleMapService::Get().TryGetKey(queue) == createdQueue.Key &&
         createdObject.Key != 0 &&
         HandleMapService::Get().TryGetKey(memObject) == createdObject.Key));
  HandleArgument<cl_command_queue> releasedQueue(queue);
  UpdateReleasedHandle(manager, releasedQueue);
  HandleArgument<cl_mem> releasedObject(memObject);
  UpdateReleasedHandle(manager, releasedObject);
  UNSCOPED_INFO("which their last releases end");
  CHECK((releasedQueue.Key == createdQueue.Key && ReleaseHandle(releasedQueue) &&
         releasedObject.Key == createdObject.Key && ReleaseHandle(releasedObject) &&
         HandleMapService::Get().TryGetKey(queue) == 0 &&
         HandleMapService::Get().TryGetKey(memObject) == 0));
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
  UNSCOPED_INFO("an export of OpenCL is found by its command");
  CHECK(RecordedExportKey(0x7002, 12) == 11);
  ExportedHandlesReleased(3);
  UNSCOPED_INFO("the release of the semaphore removes its exports");
  CHECK(RecordedExportKey(0x7002, 13) == 0);
  UNSCOPED_INFO("the release of the semaphore keeps the exports of Vulkan");
  CHECK(RecordedExportKey(vulkanHandle, 13) == 10);
  service.RemoveRecordedExports(vulkanSemaphore);
}

// A device that supports priorities of queues, with the extension last, and one that does not.
const auto PRIORITY_DEVICE = reinterpret_cast<cl_device_id>(uintptr_t{0x1300});
const auto PLAIN_DEVICE = reinterpret_cast<cl_device_id>(uintptr_t{0x1400});
// One with priorities whose queries fail the first `g_FailedQueries` times.
const auto FLAKY_DEVICE = reinterpret_cast<cl_device_id>(uintptr_t{0x1500});
size_t g_FailedQueries = 0;
size_t g_DeviceInfoCalls = 0;

cl_int CL_API_CALL FakeGetDeviceInfo(
    cl_device_id device, cl_device_info name, size_t size, void* value, size_t* sizeRet) {
  ++g_DeviceInfoCalls;
  if (name != CL_DEVICE_EXTENSIONS) {
    return CL_INVALID_VALUE;
  }
  if (device == FLAKY_DEVICE && g_FailedQueries != 0) {
    --g_FailedQueries;
    return CL_OUT_OF_HOST_MEMORY;
  }
  const std::string extensions = device == PLAIN_DEVICE ? "cl_khr_throttle_hints cl_khr_fp64"
                                                        : "cl_khr_fp64 cl_khr_priority_hints";
  if (sizeRet != nullptr) {
    *sizeRet = extensions.size() + 1;
  }
  if (value != nullptr) {
    if (size <= extensions.size()) {
      return CL_INVALID_VALUE;
    }
    std::memcpy(value, extensions.c_str(), extensions.size() + 1);
  }
  return CL_SUCCESS;
}

// A read of shared memory through a device copies on a queue of low priority, which a device
// takes only with cl_khr_priority_hints.
void TestDeviceReadsNeedPriorityHints() {
  const auto getDeviceInfo = g_DispatchTable.clGetDeviceInfo.exchange(&FakeGetDeviceInfo);
  g_DeviceInfoCalls = 0;
  UNSCOPED_INFO("a device with priorities of queues reads shared memory");
  CHECK(DeviceReadRefusal(PRIORITY_DEVICE).empty());
  const std::string refusal = DeviceReadRefusal(PLAIN_DEVICE);
  UNSCOPED_INFO("one without is refused, naming the extension and what to do");
  CHECK((refusal.find("without cl_khr_priority_hints") != std::string::npos &&
         refusal.find("Record the stream on a system") != std::string::npos));
  UNSCOPED_INFO("each device is asked once");
  CHECK((DeviceReadRefusal(PLAIN_DEVICE) == refusal && DeviceReadRefusal(PRIORITY_DEVICE).empty() &&
         g_DeviceInfoCalls == 4));
  g_FailedQueries = 1;
  const std::string unknown = DeviceReadRefusal(FLAKY_DEVICE);
  UNSCOPED_INFO("one whose query failed is refused for that, not for lacking the extension");
  CHECK((unknown.find("CL_DEVICE_EXTENSIONS failed with -6") != std::string::npos &&
         unknown.find("without cl_khr_priority_hints") == std::string::npos));
  UNSCOPED_INFO("and asked again");
  CHECK(DeviceReadRefusal(FLAKY_DEVICE).empty());
  g_DispatchTable.clGetDeviceInfo.store(getDeviceInfo);
}

// The host memory of USM a read through a device copies into, and how it was freed.
uint8_t g_Staging[16];
bool g_StagingFreed = false;
bool g_BlockingFree = false;

void* CL_API_CALL
FakeHostMemAlloc(cl_context, const cl_mem_properties_intel*, size_t size, cl_uint, cl_int* result) {
  *result = size <= sizeof(g_Staging) ? CL_SUCCESS : CL_OUT_OF_HOST_MEMORY;
  return *result == CL_SUCCESS ? g_Staging : nullptr;
}

cl_int CL_API_CALL FakeMemFree(cl_context, void* pointer) {
  g_StagingFreed = pointer == g_Staging;
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeMemBlockingFree(cl_context, void*) {
  g_BlockingFree = true;
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeEnqueueMemcpy(cl_command_queue,
                                     cl_bool blocking,
                                     void* destination,
                                     const void* source,
                                     size_t size,
                                     cl_uint,
                                     const cl_event*,
                                     cl_event*) {
  if (!blocking) {
    return CL_INVALID_OPERATION;
  }
  std::memcpy(destination, source, size);
  return CL_SUCCESS;
}

void* CL_API_CALL FakeExtensionFunction(cl_platform_id, const char* name) {
  const std::string function = name;
  if (function == "clHostMemAllocINTEL") {
    return reinterpret_cast<void*>(&FakeHostMemAlloc);
  }
  if (function == "clMemFreeINTEL") {
    return reinterpret_cast<void*>(&FakeMemFree);
  }
  if (function == "clMemBlockingFreeINTEL") {
    return reinterpret_cast<void*>(&FakeMemBlockingFree);
  }
  if (function == "clEnqueueMemcpyINTEL") {
    return reinterpret_cast<void*>(&FakeEnqueueMemcpy);
  }
  return nullptr;
}

// A blocking free of USM may also wait for commands of other threads, which may wait for the
// thread that reads through a device.
void TestDeviceReadsFreeTheirHostMemoryAtOnce() {
  const auto lookUp =
      g_DispatchTable.clGetExtensionFunctionAddressForPlatform.exchange(&FakeExtensionFunction);
  const auto platform = reinterpret_cast<cl_platform_id>(uintptr_t{0x1600});
  const uint8_t source[4] = {1, 2, 3, 4};
  uint8_t destination[4] = {};
  const std::string failure =
      CopyThroughHostMemory(platform, nullptr, nullptr, source, destination, sizeof(source));
  UNSCOPED_INFO("a read through a device copies through host memory of USM");
  CHECK((failure.empty() && std::memcmp(source, destination, sizeof(source)) == 0));
  UNSCOPED_INFO("which it frees without waiting for other commands");
  CHECK((g_StagingFreed && !g_BlockingFree));
  g_DispatchTable.clGetExtensionFunctionAddressForPlatform.store(lookUp);
}

std::vector<cl_event> g_WaitedEvents;
cl_int g_WaitResult = CL_SUCCESS;
// A byte that a command writes, which the host sees only once it waited for the command.
uint8_t* g_ArrivesOnWait = nullptr;

cl_int CL_API_CALL FakeWaitForEvents(cl_uint count, const cl_event* events) {
  g_WaitedEvents.insert(g_WaitedEvents.end(), events, events + count);
  if (uint8_t* arrives = std::exchange(g_ArrivesOnWait, nullptr)) {
    *arrives = 1;
  }
  return g_WaitResult;
}

void TestNoWaitForCompletedCommandsInACallback() {
  const auto wait = g_DispatchTable.clWaitForEvents.exchange(&FakeWaitForEvents);
  const auto event = reinterpret_cast<cl_event>(uintptr_t{0x1700});
  g_WaitedEvents.clear();
  cl_int inside = CL_INVALID_OPERATION;
  {
    const UsmMemoryService::CallbackScope scope;
    inside = WaitForCompletedCommands(1, &event);
  }
  UNSCOPED_INFO("a wait in a callback of the application does not reach the driver");
  CHECK((inside == CL_SUCCESS && g_WaitedEvents.empty()));
  UNSCOPED_INFO("which it does outside of one");
  CHECK((WaitForCompletedCommands(1, &event) == CL_SUCCESS &&
         g_WaitedEvents == std::vector<cl_event>{event}));
  g_DispatchTable.clWaitForEvents.store(wait);
}

cl_int g_EventStatus = CL_COMPLETE;

cl_int CL_API_CALL
FakeStatusEventInfo(cl_event, cl_event_info name, size_t size, void* value, size_t*) {
  if (name != CL_EVENT_COMMAND_EXECUTION_STATUS || size < sizeof(cl_int)) {
    return CL_INVALID_VALUE;
  }
  *static_cast<cl_int*>(value) = g_EventStatus;
  return CL_SUCCESS;
}

cl_int CL_API_CALL FakeEventReference(cl_event) {
  return CL_SUCCESS;
}

// A command that a query of its status reports complete is waited for before the recorder reads
// what it wrote. This gives the service the driver of the recorder, so only the test of a failed
// wait may follow it.
void TestUsmSyncPointWaitsForCompletedCommands() {
  const auto layer = CreateUsmMemoryLayer();
  const auto wait = g_DispatchTable.clWaitForEvents.exchange(&FakeWaitForEvents);
  const auto info = g_DispatchTable.clGetEventInfo.exchange(&FakeStatusEventInfo);
  const auto retain = g_DispatchTable.clRetainEvent.exchange(&FakeEventReference);
  const auto release = g_DispatchTable.clReleaseEvent.exchange(&FakeEventReference);
  auto& usm = UsmMemoryService::Get();
  std::vector<uint8_t> memory(UsmMemoryService::PAGE_SIZE);
  const auto address = reinterpret_cast<uint64_t>(memory.data());
  usm.Allocated(address, memory.size(), false);
  const auto event = reinterpret_cast<cl_event>(uintptr_t{0x1800});
  g_WaitedEvents.clear();
  usm.WrittenAt(address, QUEUE, 1, event, false);
  g_EventStatus = CL_QUEUED;
  usm.Waited();
  UNSCOPED_INFO("a sync point does not wait for a queued command");
  CHECK(g_WaitedEvents.empty());
  g_EventStatus = CL_COMPLETE;
  g_ArrivesOnWait = &memory[0];
  usm.Waited();
  g_ArrivesOnWait = nullptr;
  UNSCOPED_INFO("a sync point waits for the command a status query reports complete");
  CHECK(g_WaitedEvents == std::vector<cl_event>{event});
  UNSCOPED_INFO("what the command wrote is not taken for a write of the host");
  CHECK(usm.CaptureAt(address).empty());
  memory[1] = 2;
  UNSCOPED_INFO("which a later write of the host is");
  CHECK(usm.CaptureAt(address).size() == 1);
  usm.WrittenAt(address, QUEUE, 1, reinterpret_cast<cl_event>(uintptr_t{0x1801}), false);
  g_EventStatus = CL_OUT_OF_RESOURCES;
  usm.Waited();
  g_EventStatus = CL_COMPLETE;
  UNSCOPED_INFO("a sync point does not wait for a command that failed");
  CHECK(g_WaitedEvents == std::vector<cl_event>{event});
  usm.Freed(address, usm.Freeing(address));
  g_DispatchTable.clWaitForEvents.store(wait);
  g_DispatchTable.clGetEventInfo.store(info);
  g_DispatchTable.clRetainEvent.store(retain);
  g_DispatchTable.clReleaseEvent.store(release);
}

// When the wait fails, a later one would take what the host wrote meanwhile for what the command
// wrote, so the recording stops. The failure stays, so this runs last.
void TestUsmSyncPointWhoseWaitFails() {
  const auto wait = g_DispatchTable.clWaitForEvents.exchange(&FakeWaitForEvents);
  const auto info = g_DispatchTable.clGetEventInfo.exchange(&FakeStatusEventInfo);
  const auto retain = g_DispatchTable.clRetainEvent.exchange(&FakeEventReference);
  const auto release = g_DispatchTable.clReleaseEvent.exchange(&FakeEventReference);
  auto& usm = UsmMemoryService::Get();
  std::vector<uint8_t> memory(UsmMemoryService::PAGE_SIZE);
  const auto address = reinterpret_cast<uint64_t>(memory.data());
  usm.Allocated(address, memory.size(), false);
  usm.WrittenAt(address, QUEUE, 1, reinterpret_cast<cl_event>(uintptr_t{0x1a00}), false);
  UNSCOPED_INFO("the recording goes on before the wait");
  CHECK(!usm.Failure().has_value());
  g_WaitResult = CL_OUT_OF_RESOURCES;
  usm.Waited();
  UNSCOPED_INFO("a sync point whose wait fails stops the recording");
  CHECK(usm.Failure().has_value());
  g_WaitResult = CL_SUCCESS;
  usm.Freed(address, usm.Freeing(address));
  g_DispatchTable.clWaitForEvents.store(wait);
  g_DispatchTable.clGetEventInfo.store(info);
  g_DispatchTable.clRetainEvent.store(retain);
  g_DispatchTable.clReleaseEvent.store(release);
}

// Whether a capture point in the free callback found what the host wrote to the memory.
bool g_FreeCallbackCaptured = false;

void CL_CALLBACK WriteAndCapture(cl_command_queue, cl_uint, void* pointers[], void*) {
  static_cast<uint8_t*>(pointers[0])[0] = 1;
  g_FreeCallbackCaptured =
      !UsmMemoryService::Get().CaptureAt(reinterpret_cast<uint64_t>(pointers[0])).empty();
}

cl_int CL_API_CALL
FakeEnqueueSvmFree(cl_command_queue queue,
                   cl_uint count,
                   void* pointers[],
                   void(CL_CALLBACK* freeFunction)(cl_command_queue, cl_uint, void*[], void*),
                   void* userData,
                   cl_uint,
                   const cl_event*,
                   cl_event*) {
  freeFunction(queue, count, pointers, userData);
  return CL_SUCCESS;
}

// Given a callback, which the driver may run during the enqueue, the application frees the memory
// in it, and may use the memory until then.
void TestSvmFreeCallbackKeepsTheMemory() {
  auto& usm = UsmMemoryService::Get();
  std::vector<uint8_t> memory(UsmMemoryService::PAGE_SIZE);
  void* pointers[] = {memory.data()};
  const auto address = reinterpret_cast<uint64_t>(memory.data());
  const uint64_t id = usm.Allocated(address, memory.size(), false);
  const auto enqueueSvmFree = g_DispatchTable.clEnqueueSVMFree.exchange(&FakeEnqueueSvmFree);
  const cl_int result = Wrapper<decltype(&::clEnqueueSVMFree)>("clEnqueueSVMFree")(
      QUEUE, 1, pointers, &WriteAndCapture, nullptr, 0, nullptr, nullptr);
  g_DispatchTable.clEnqueueSVMFree.store(enqueueSvmFree);
  UNSCOPED_INFO("a capture point in the callback reads what the host wrote to the memory");
  CHECK((result == CL_SUCCESS && g_FreeCallbackCaptured));
  UNSCOPED_INFO("the memory is kept until the application frees it");
  CHECK(usm.AllocationAt(address) == id);
  usm.Freed(address, usm.Freeing(address));
}

bool g_GotApplicationCallback = false;

void CL_CALLBACK IgnoreEvent(cl_event, cl_int, void*) {}

cl_int CL_API_CALL FakeSetEventCallback(cl_event,
                                        cl_int,
                                        void(CL_CALLBACK* notify)(cl_event, cl_int, void*),
                                        void* userData) {
  g_GotApplicationCallback = notify == &IgnoreEvent && userData == &g_GotApplicationCallback;
  return CL_SUCCESS;
}

// Without a stream and plugins, here with the trace only, nothing needs to know the callbacks.
void TestCallbackReachesTheDriverWithoutPlugins() {
  const auto setEventCallback = g_DispatchTable.clSetEventCallback.exchange(&FakeSetEventCallback);
  Wrapper<decltype(&::clSetEventCallback)>("clSetEventCallback")(
      reinterpret_cast<cl_event>(uintptr_t{0x1900}), CL_COMPLETE, &IgnoreEvent,
      &g_GotApplicationCallback);
  g_DispatchTable.clSetEventCallback.store(setEventCallback);
  UNSCOPED_INFO("the driver gets the application's callback and user data");
  CHECK(g_GotApplicationCallback);
}

// Once the driver destroyed a tracing handle, another thread may create one at its address
// before the destroying call returned.
void TestTracingHandleAtTheAddressOfADestroyedOne() {
  using Callback = void (*)(void*);
  const Callback ignore = [](void*) {};
  const auto handle = reinterpret_cast<cl_tracing_handle>(0x10);
  ApplicationCallback destroyed(ignore, nullptr, CallbackCalls::Repeatedly, true);
  destroyed.KeptWithTracingHandle(handle);
  std::unique_ptr<ApplicationCallbackData> taken = TakeTracingCallbackData(handle);
  ApplicationCallback created(ignore, nullptr, CallbackCalls::Repeatedly, true);
  void* const createdData = created.UserData();
  created.KeptWithTracingHandle(handle);
  taken.reset();
  UNSCOPED_INFO(
      "the data of a tracing handle is taken before the driver destroys it, so that of one "
      "created at its address meanwhile is kept");
  CHECK(TakeTracingCallbackData(handle).get() == createdData);
}

TEST_CASE("OpenCL recorder wrappers: driver calls with tracing enabled",
          "[OpenCL][recorderWrappers]") {
  plog::init(plog::warning, &g_Warnings);
  auto& config = gits::Configurator::GetMutable().common;
  config.recorder.enabled = false;
  config.shared.trace.enabled = true;
  config.recorder.plugins.clear();
  config.player.outputTracePath =
      std::filesystem::temp_directory_path() / "OpenCL_recorder_wrappers_test";
  InstallFakes();
  // The recorder keeps its driver and any USM failure for the life of the process.
  // Exercise the failed wait last.
  TestMissingIncludeDirectoryIsHeldEmpty();
  TestImagesWithoutMemoryReachTheDriver();
  TestRectangleWithoutMemoryReachesTheDriver();
  TestMemoryOfUncountedSizeReachesTheDriver();
  TestFineGrainedSvmAllocation();
  TestReleasedSemaphoreKeepsExportsOfOtherApis();
  TestMemObjectUpdateReadsOnItsOwnQueue();
  TestQueueOfContext();
  TestHostPtrChecksOnlyOnQueuesOfTheContext();
  TestTraceGivesObjectsKeys();
  TestTracingHandleAtTheAddressOfADestroyedOne();
  TestDeviceReadsNeedPriorityHints();
  TestDeviceReadsFreeTheirHostMemoryAtOnce();
  TestSvmFreeCallbackKeepsTheMemory();
  TestCallbackReachesTheDriverWithoutPlugins();
  TestNoWaitForCompletedCommandsInACallback();
  TestUsmSyncPointWaitsForCompletedCommands();
  TestUsmSyncPointWhoseWaitFails();
}

} // namespace

} // namespace gits::opencl
