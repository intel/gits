// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "hostMemoryCheck.h"

#include "clDispatchAuto.h"
#include "handleMapService.h"
#include "recorderWrappers.h"
#include "svmService.h"

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace gits::opencl {

namespace {

constexpr std::string_view USM_EXTENSION = "cl_intel_unified_shared_memory";

// Whether `device` supports cl_intel_unified_shared_memory, or nothing if the driver does not
// answer.
std::optional<bool> SupportsUsm(cl_device_id device) {
  const auto getDeviceInfo = g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire);
  size_t size = 0;
  if (getDeviceInfo(device, CL_DEVICE_EXTENSIONS, 0, nullptr, &size) != CL_SUCCESS) {
    return std::nullopt;
  }
  std::string extensions(size, '\0');
  if (getDeviceInfo(device, CL_DEVICE_EXTENSIONS, size, extensions.data(), nullptr) != CL_SUCCESS) {
    return std::nullopt;
  }
  size_t position = 0;
  while ((position = extensions.find(USM_EXTENSION, position)) != std::string::npos) {
    const size_t end = position + USM_EXTENSION.size();
    if ((position == 0 || extensions[position - 1] == ' ') &&
        (end == extensions.size() || extensions[end] == ' ' || extensions[end] == '\0')) {
      return true;
    }
    position = end;
  }
  return false;
}

// The platform of the devices of `context`, or null if the driver does not answer.
cl_platform_id PlatformOf(cl_context context) {
  const auto getContextInfo = g_DispatchTable.clGetContextInfo.load(std::memory_order_acquire);
  size_t size = 0;
  if (getContextInfo(context, CL_CONTEXT_DEVICES, 0, nullptr, &size) != CL_SUCCESS ||
      size < sizeof(cl_device_id)) {
    return nullptr;
  }
  std::vector<cl_device_id> devices(size / sizeof(cl_device_id));
  cl_platform_id platform = nullptr;
  if (getContextInfo(context, CL_CONTEXT_DEVICES, size, devices.data(), nullptr) != CL_SUCCESS ||
      g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire)(
          devices[0], CL_DEVICE_PLATFORM, sizeof(platform), &platform, nullptr) != CL_SUCCESS) {
    return nullptr;
  }
  return platform;
}

// What `platform` returns for clGetMemAllocInfoINTEL, which is null if none of its devices
// supports the extension; nothing if the driver does not answer, or returns no function for
// a platform whose devices support the extension.
std::optional<clGetMemAllocInfoINTEL_fn> LookUpGetMemAllocInfo(cl_platform_id platform) {
  const auto getDeviceIds = g_DispatchTable.clGetDeviceIDs.load(std::memory_order_acquire);
  cl_uint count = 0;
  if (getDeviceIds(platform, CL_DEVICE_TYPE_ALL, 0, nullptr, &count) != CL_SUCCESS || count == 0) {
    return std::nullopt;
  }
  std::vector<cl_device_id> devices(count);
  if (getDeviceIds(platform, CL_DEVICE_TYPE_ALL, count, devices.data(), nullptr) != CL_SUCCESS) {
    return std::nullopt;
  }
  bool supported = false;
  for (const cl_device_id device : devices) {
    const std::optional<bool> supports = SupportsUsm(device);
    if (!supports) {
      return std::nullopt;
    }
    supported = supported || *supports;
  }
  if (!supported) {
    return nullptr;
  }
  const auto function = reinterpret_cast<clGetMemAllocInfoINTEL_fn>(
      g_DispatchTable.clGetExtensionFunctionAddressForPlatform.load(std::memory_order_acquire)(
          platform, "clGetMemAllocInfoINTEL"));
  if (function == nullptr) {
    return std::nullopt;
  }
  return function;
}

// Why the recorder cannot check `what` of `command` without clGetMemAllocInfoINTEL.
std::string UnknownUsm(const char* command, const std::string& what) {
  return "The OpenCL driver does not tell whether the platform of the context of " +
         std::string(command) +
         " supports cl_intel_unified_shared_memory, or returns no clGetMemAllocInfoINTEL for a "
         "platform whose devices support it, so the recorder cannot check " +
         what;
}

// The functions LookUpGetMemAllocInfo found, by platform: the extension function belongs to
// a platform, and one driver may have platforms with and without the extension. Also by the
// key of a context, so that a context known before is not asked for its platform again; its
// handle may later be that of another context, its key never.
std::mutex g_Mutex;
std::unordered_map<cl_platform_id, clGetMemAllocInfoINTEL_fn> g_GetMemAllocInfo;
std::unordered_map<GITSKey, clGetMemAllocInfoINTEL_fn> g_GetMemAllocInfoOfContext;

// The clGetMemAllocInfoINTEL of the platform of `context`, looked up the first time for the
// platform; null if the platform has none, nothing if the driver does not answer.
std::optional<clGetMemAllocInfoINTEL_fn> GetMemAllocInfo(cl_context context) {
  const GITSKey contextKey = HandleMapService::Get().TryGetKey(context);
  if (contextKey != 0) {
    std::lock_guard<std::mutex> lock(g_Mutex);
    const auto it = g_GetMemAllocInfoOfContext.find(contextKey);
    if (it != g_GetMemAllocInfoOfContext.end()) {
      return it->second;
    }
  }
  const cl_platform_id platform = PlatformOf(context);
  if (platform == nullptr) {
    return std::nullopt;
  }
  std::optional<clGetMemAllocInfoINTEL_fn> function;
  {
    std::lock_guard<std::mutex> lock(g_Mutex);
    const auto it = g_GetMemAllocInfo.find(platform);
    if (it != g_GetMemAllocInfo.end()) {
      function = it->second;
    }
  }
  if (!function) {
    function = LookUpGetMemAllocInfo(platform);
    if (!function) {
      return std::nullopt;
    }
  }
  std::lock_guard<std::mutex> lock(g_Mutex);
  g_GetMemAllocInfo.emplace(platform, *function);
  if (contextKey != 0) {
    g_GetMemAllocInfoOfContext.emplace(contextKey, *function);
  }
  return function;
}

cl_context ContextOf(cl_command_queue queue) {
  cl_context context = nullptr;
  g_DispatchTable.clGetCommandQueueInfo.load(std::memory_order_acquire)(
      queue, CL_QUEUE_CONTEXT, sizeof(context), &context, nullptr);
  return context;
}

cl_context ContextOf(cl_context context) {
  return context;
}

cl_context ContextOf(cl_kernel kernel) {
  cl_context context = nullptr;
  g_DispatchTable.clGetKernelInfo.load(std::memory_order_acquire)(
      kernel, CL_KERNEL_CONTEXT, sizeof(context), &context, nullptr);
  return context;
}

cl_context ContextOf(cl_program program) {
  cl_context context = nullptr;
  g_DispatchTable.clGetProgramInfo.load(std::memory_order_acquire)(
      program, CL_PROGRAM_CONTEXT, sizeof(context), &context, nullptr);
  return context;
}

template <typename Object>
bool Check(const char* command, const char* name, Object object, const void* pointer) {
  if (pointer == nullptr || object == nullptr ||
      SvmService::Get().Find(reinterpret_cast<uintptr_t>(pointer)) != nullptr) {
    return true;
  }
  const cl_context context = ContextOf(object);
  if (context == nullptr) {
    return true;
  }
  const std::optional<clGetMemAllocInfoINTEL_fn> getMemAllocInfo = GetMemAllocInfo(context);
  if (!getMemAllocInfo) {
    RefuseForStream(command,
                    UnknownUsm(command, "that " + std::string(name) +
                                            " is not memory that a device allocated, which the "
                                            "host cannot read."),
                    "is given to the trace and plugins as usual");
    return true;
  }
  if (*getMemAllocInfo == nullptr) {
    return true;
  }
  cl_unified_shared_memory_type_intel type = CL_MEM_TYPE_UNKNOWN_INTEL;
  if ((*getMemAllocInfo)(context, pointer, CL_MEM_ALLOC_TYPE_INTEL, sizeof(type), &type, nullptr) !=
          CL_SUCCESS ||
      type != CL_MEM_TYPE_DEVICE_INTEL) {
    return true;
  }
  RefuseForStream(command,
                  std::string(name) +
                      " points to memory that a device allocated through "
                      "cl_intel_unified_shared_memory (clDeviceMemAllocINTEL), which the host "
                      "cannot read, and which the OpenCL recorder did not see allocated.",
                  "goes to the driver without the trace and plugins seeing it");
  return false;
}

constexpr std::string_view SYSTEM_SVM_REASON =
    "memory of the host, which kernels read and write and the application writes without a "
    "command, so a stream cannot hold what it wrote. The OpenCL recorder does not support "
    "fine-grained system shared virtual memory.";

// Whether a device of `context` supports fine-grained system shared virtual memory, or nothing
// if the driver does not answer. The answer is kept for each context, which is known by its key.
std::unordered_map<GITSKey, bool> g_SystemSvmOfContext;

std::optional<bool> AskSystemSvm(cl_context context) {
  const auto getContextInfo = g_DispatchTable.clGetContextInfo.load(std::memory_order_acquire);
  const auto getDeviceInfo = g_DispatchTable.clGetDeviceInfo.load(std::memory_order_acquire);
  size_t size = 0;
  if (getContextInfo(context, CL_CONTEXT_DEVICES, 0, nullptr, &size) != CL_SUCCESS) {
    return std::nullopt;
  }
  std::vector<cl_device_id> devices(size / sizeof(cl_device_id));
  if (getContextInfo(context, CL_CONTEXT_DEVICES, devices.size() * sizeof(cl_device_id),
                     devices.data(), nullptr) != CL_SUCCESS) {
    return std::nullopt;
  }
  for (const cl_device_id device : devices) {
    cl_device_svm_capabilities capabilities = 0;
    const cl_int result = getDeviceInfo(device, CL_DEVICE_SVM_CAPABILITIES, sizeof(capabilities),
                                        &capabilities, nullptr);
    // A device of OpenCL before 2.0 does not know the query and has no shared virtual memory.
    if (result != CL_SUCCESS && result != CL_INVALID_VALUE) {
      return std::nullopt;
    }
    if (result == CL_SUCCESS && (capabilities & CL_DEVICE_SVM_FINE_GRAIN_SYSTEM) != 0) {
      return true;
    }
  }
  return false;
}

// Whether a device of `context` supports fine-grained system shared virtual memory. Without an
// answer of the driver, the check of `command` is refused (see RefuseForStream), and without a
// stream the context is taken for one without such a device.
bool SupportsSystemSvm(const char* command, cl_context context) {
  const GITSKey contextKey = HandleMapService::Get().TryGetKey(context);
  if (contextKey != 0) {
    std::lock_guard<std::mutex> lock(g_Mutex);
    const auto it = g_SystemSvmOfContext.find(contextKey);
    if (it != g_SystemSvmOfContext.end()) {
      return it->second;
    }
  }
  const std::optional<bool> supported = AskSystemSvm(context);
  if (!supported) {
    RefuseForStream(command,
                    "The OpenCL driver does not tell whether a device of the context of " +
                        std::string(command) +
                        " supports fine-grained system shared virtual memory, so the recorder "
                        "cannot check that the addresses it passes are in memory a stream can "
                        "hold.",
                    "is given to the trace and plugins as usual");
    return false;
  }
  if (contextKey != 0) {
    std::lock_guard<std::mutex> lock(g_Mutex);
    g_SystemSvmOfContext.emplace(contextKey, *supported);
  }
  return *supported;
}

// Whether `pointer` is in, or at the end of, an allocation the recorder keeps (see
// svmService.h).
bool InSvmAllocation(const void* pointer) {
  const auto address = reinterpret_cast<uintptr_t>(pointer);
  auto& svm = SvmService::Get();
  return svm.Find(address) != nullptr || svm.Find(address - 1) != nullptr;
}

template <typename Object>
void CheckSystemSvm(const char* command, Object object, const void* pointer) {
  if (pointer == nullptr || object == nullptr || InSvmAllocation(pointer)) {
    return;
  }
  const cl_context context = ContextOf(object);
  if (context == nullptr || !SupportsSystemSvm(command, context)) {
    return;
  }
  const std::optional<clGetMemAllocInfoINTEL_fn> getMemAllocInfo = GetMemAllocInfo(context);
  if (!getMemAllocInfo) {
    RefuseForStream(command,
                    UnknownUsm(command, "whether the address it passes, in no shared virtual "
                                        "memory that clSVMAlloc allocated, is in unified shared "
                                        "memory or in " +
                                            std::string(SYSTEM_SVM_REASON)),
                    "is given to the trace and plugins as usual");
    return;
  }
  if (*getMemAllocInfo != nullptr) {
    cl_unified_shared_memory_type_intel type = CL_MEM_TYPE_UNKNOWN_INTEL;
    const cl_int result =
        (*getMemAllocInfo)(context, pointer, CL_MEM_ALLOC_TYPE_INTEL, sizeof(type), &type, nullptr);
    if (result == CL_SUCCESS && type != CL_MEM_TYPE_UNKNOWN_INTEL) {
      return;
    }
  }
  RefuseForStream(command,
                  std::string(command) +
                      " passes an address in no shared virtual memory that clSVMAlloc allocated, "
                      "nor in unified shared memory, to a device that supports fine-grained "
                      "system shared virtual memory "
                      "(CL_DEVICE_SVM_FINE_GRAIN_SYSTEM). The address may be in " +
                      std::string(SYSTEM_SVM_REASON),
                  "is given to the trace and plugins as usual");
}

} // namespace

bool CheckHostMemory(const char* command,
                     const char* name,
                     cl_command_queue object,
                     const void* pointer) {
  return Check(command, name, object, pointer);
}

bool CheckHostMemory(const char* command,
                     const char* name,
                     cl_context object,
                     const void* pointer) {
  return Check(command, name, object, pointer);
}

bool CheckHostMemory(const char* command, const char* name, cl_kernel object, const void* pointer) {
  return Check(command, name, object, pointer);
}

bool CheckHostMemory(const char* command,
                     const char* name,
                     cl_program object,
                     const void* pointer) {
  return Check(command, name, object, pointer);
}

void CheckSystemSvmPointer(const char* command, cl_kernel object, const void* pointer) {
  CheckSystemSvm(command, object, pointer);
}

void CheckSystemSvmPointer(const char* command, cl_command_queue object, const void* pointer) {
  CheckSystemSvm(command, object, pointer);
}

void CheckKernelExecInfo(cl_kernel kernel,
                         cl_kernel_exec_info name,
                         size_t size,
                         const void* value) {
  if (value == nullptr || kernel == nullptr) {
    return;
  }
  if (name == CL_KERNEL_EXEC_INFO_SVM_PTRS || name == CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL) {
    const auto* pointers = static_cast<void* const*>(value);
    for (size_t i = 0; i < size / sizeof(void*); ++i) {
      CheckSystemSvm("clSetKernelExecInfo", kernel, pointers[i]);
    }
    return;
  }
  if (name != CL_KERNEL_EXEC_INFO_SVM_FINE_GRAIN_SYSTEM || size != sizeof(cl_bool) ||
      *static_cast<const cl_bool*>(value) == CL_FALSE) {
    return;
  }
  const cl_context context = ContextOf(kernel);
  if (context == nullptr || !SupportsSystemSvm("clSetKernelExecInfo", context)) {
    return;
  }
  RefuseForStream("clSetKernelExecInfo",
                  "clSetKernelExecInfo lets a kernel use fine-grained system shared virtual "
                  "memory (CL_KERNEL_EXEC_INFO_SVM_FINE_GRAIN_SYSTEM), which is " +
                      std::string(SYSTEM_SVM_REASON),
                  "is given to the trace and plugins as usual");
}

void LocateAddress(SvmOrHostPointerArgument& arg, const void* address, size_t bytesRead) {
  arg.InHostMemory = address != nullptr && SvmService::Get().Find(arg.Value) == nullptr;
  if (arg.InHostMemory && bytesRead != 0) {
    const auto* bytes = static_cast<const uint8_t*>(address);
    arg.Data.assign(bytes, bytes + bytesRead);
  }
}

void RefuseUncountedHostBytes(const char* command,
                              const char* name,
                              const HostBytes& bytes,
                              bool succeeded) {
  if (!bytes.Failure || !succeeded) {
    return;
  }
  RefuseForStream(command,
                  std::string(command) +
                      " succeeded, but the OpenCL recorder cannot count the "
                      "bytes it read through " +
                      name + ": " + *bytes.Failure + " The stream cannot hold the memory.",
                  "is given to the trace and plugins without the memory");
}

} // namespace gits::opencl
