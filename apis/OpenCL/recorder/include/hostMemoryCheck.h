// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "clTypes.h"

#include <cstddef>
#include <exception>
#include <optional>
#include <string>
#include <utility>

namespace gits::opencl {

// Whether the recorder can copy the memory a command reads through the parameter `name` of the
// command `command`, at `pointer`. It cannot if that is memory that a device allocated through
// cl_intel_unified_shared_memory (clDeviceMemAllocINTEL) and the recorder did not see allocated:
// the host cannot read such memory, and the stream cannot hold it by address. A stream being
// recorded then stops instead of the application crashing (see RefuseForStream); otherwise the
// wrapper passes the command to the driver without capturing it. The driver of `object`, the
// queue, context, kernel or program of the command, is asked about the pointer in the context of
// the object, if a device of the platform of the context supports the extension; a platform is
// asked that once. A null pointer, one the driver does not answer about, and one in an allocation
// the recorder keeps, which the stream holds by address (LocateAddress), are left to the command.
[[nodiscard]] bool CheckHostMemory(const char* command,
                                   const char* name,
                                   cl_command_queue object,
                                   const void* pointer);
[[nodiscard]] bool CheckHostMemory(const char* command,
                                   const char* name,
                                   cl_context object,
                                   const void* pointer);
[[nodiscard]] bool CheckHostMemory(const char* command,
                                   const char* name,
                                   cl_kernel object,
                                   const void* pointer);
[[nodiscard]] bool CheckHostMemory(const char* command,
                                   const char* name,
                                   cl_program object,
                                   const void* pointer);

// A device that supports fine-grained system shared virtual memory
// (CL_DEVICE_SVM_FINE_GRAIN_SYSTEM) lets kernels read and write any memory of the host, which
// the application writes without a command, so a stream cannot hold what it wrote. A stream
// being recorded stops (see RefuseForStream) where the command `command` passes `pointer` to
// such a device, in the context of `object`, if the pointer is in no allocation the recorder
// keeps (see svmService.h), nor at its end, as a kernel may get the end of an array, and the
// driver does not know it as unified shared memory (USM). A null pointer is left to the
// command. A stream being recorded also stops where the driver does not tell whether a device of
// the context supports such memory.
void CheckSystemSvmPointer(const char* command, cl_kernel object, const void* pointer);
void CheckSystemSvmPointer(const char* command, cl_command_queue object, const void* pointer);

// As CheckSystemSvmPointer for the addresses of CL_KERNEL_EXEC_INFO_SVM_PTRS and
// CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL, and a stream being recorded stops where the application
// sets CL_KERNEL_EXEC_INFO_SVM_FINE_GRAIN_SYSTEM to CL_TRUE for a kernel of such a device.
void CheckKernelExecInfo(cl_kernel kernel,
                         cl_kernel_exec_info name,
                         size_t size,
                         const void* value);

// Gives `arg` where `address` is: in an allocation the recorder keeps (see svmService.h), which
// the stream holds as the address, or in the memory of the host, of which `arg` refers to the
// `bytesRead` bytes the command reads. The application may change them once the call returned,
// so the layers read them before.
void LocateAddress(SvmOrHostPointerArgument& arg, const void* address, size_t bytesRead);

// The bytes of the memory of the host a command reads, or why they cannot be counted: they
// come from other arguments, which may be invalid, such as image dimensions whose size does not
// fit into memory.
struct HostBytes {
  size_t Count{};
  std::optional<std::string> Failure;
};

// The bytes `count` returns, or the message of what it throws as the failure.
template <typename Count>
HostBytes CountHostBytes(Count&& count) {
  try {
    return {std::forward<Count>(count)(), std::nullopt};
  } catch (const std::exception& exception) {
    return {0, exception.what()};
  }
}

// The command `command` reads memory of the host through `name`, of which the recorder could
// not count the bytes (`bytes`) and copied none. If the driver took the arguments anyway
// (`succeeded`), the stream cannot hold the command, and a stream being recorded stops (see
// RefuseForStream); a failed command is recorded without the memory.
void RefuseUncountedHostBytes(const char* command,
                              const char* name,
                              const HostBytes& bytes,
                              bool succeeded);

} // namespace gits::opencl
