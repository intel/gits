// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"

namespace gits::opencl {

// Whether the recorder can copy the memory a command reads through the parameter `name` of the
// command `command`, at `pointer`. It cannot if that is memory that a device allocated through
// cl_intel_unified_shared_memory (clDeviceMemAllocINTEL): the host cannot read such memory, and
// the recorder does not record device USM yet. A stream being recorded then stops instead of the
// application crashing (see RefuseForStream); otherwise the wrapper passes the command to the
// driver without capturing it. The driver of `object`, the queue, context, kernel or program of
// the command, is asked about the pointer in the context of the object, if a device of the
// platform of the context supports the extension; a platform is asked that once. A null pointer,
// or one the driver does not answer about, is left to the command.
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
// such a device, in the context of `object`, if the pointer is in no shared virtual memory that
// clSVMAlloc allocated, nor at its end, as a kernel may get the end of an array, and the driver
// does not know it as USM (that is for the USM support to tell). A null pointer is left to the
// command. A stream being recorded also stops where the driver does not tell whether a device of
// the context supports such memory.
void CheckSystemSvmPointer(const char* command, cl_kernel object, const void* pointer);
void CheckSystemSvmPointer(const char* command, cl_command_queue object, const void* pointer);

// The recorder does not record the allocations and commands of cl_intel_unified_shared_memory
// yet: a stream would hold them by name only, and the player would not replay them. A stream
// being recorded stops (see RefuseForStream) before the command `command` of the extension;
// without a stream, it is given to the trace and plugins by name, with a warning. The query
// clGetMemAllocInfoINTEL, which an application may ask about any address, is not refused.
void RefuseUsmCommand(const char* command);

// As CheckSystemSvmPointer for the addresses of CL_KERNEL_EXEC_INFO_SVM_PTRS, and a stream being
// recorded stops where the application sets CL_KERNEL_EXEC_INFO_SVM_FINE_GRAIN_SYSTEM to CL_TRUE
// for a kernel of such a device.
void CheckKernelExecInfo(cl_kernel kernel,
                         cl_kernel_exec_info name,
                         size_t size,
                         const void* value);

} // namespace gits::opencl
