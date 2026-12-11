// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"
#include "layerAuto.h"

#include <cstddef>
#include <memory>

// What the recorder does with host and shared memory of cl_intel_unified_shared_memory and with
// fine-grained shared virtual memory, which the host writes without a command, when a stream is
// recorded (see usmMemoryService.h).
//
// The capture points record what the host wrote to the memory a command reaches as
// UsmMemoryUpdateCommands before the command: a wrapper calls them before it reserves the key of
// the command (USM_CAPTURE_POINTS in codegen/generator_recorder.py). The layer of
// CreateUsmMemoryLayer follows what kernels reach, the commands that may write the memory and
// the points at which the application waited for commands.

namespace gits::opencl {

// The memory `kernel` reaches, and the allocation the byte at `address` is in.
void CaptureUsmOfKernel(cl_kernel kernel);
void CaptureUsmAt(const void* address);

// For the command `command`, which creates a memory object with `flags` from the memory at
// `hostPtr`: the memory is captured if the command copies it. An object that uses host or shared
// memory (CL_MEM_USE_HOST_PTR) would be written by the host without a command and by the device
// without the memory being reached; the recording stops (see RefuseForStream).
void CaptureUsmOfMemObject(const char* command, cl_mem_flags flags, const void* hostPtr);

// Keeps the memory `allocated` of `size` bytes and of the type `type`, which an allocation of
// `context` and `device` returned (see svmService.h); host or shared memory is kept by
// UsmMemoryService when a stream is recorded, which does not touch it. `device` is null for host
// memory.
void KeepUsmAllocation(cl_context context,
                       cl_device_id device,
                       void* allocated,
                       size_t size,
                       cl_unified_shared_memory_type_intel type);

// Before a clSVMAlloc with `flags`: fine-grained memory with atomics (CL_MEM_SVM_ATOMICS), which
// the host may write while a kernel uses it, is refused with OpenCL.Recorder.UsmHostWritesOnly
// (see RefuseForStream), and recorded with a warning without it, as shared memory of USM on a
// device with concurrent access.
void CheckSvmAllocation(cl_svm_mem_flags flags);

// Keeps the shared virtual memory `allocated` of `size` bytes and `flags` (see svmService.h).
// When a stream is recorded, fine-grained memory (CL_MEM_SVM_FINE_GRAIN_BUFFER), which the host
// writes without a command as shared memory of USM, is kept as such; of other memory
// UsmMemoryService::Placed learns the addresses.
void KeepSvmAllocation(void* allocated, size_t size, cl_svm_mem_flags flags);

// Whether the byte at `address` is in memory whose host writes the capture points record, which
// a command that copies the memory the host wrote need not hold.
bool KeepsHostWritesAt(const void* address);

// The identity of the allocation that starts at `address`, taken before a free (see
// UsmMemoryService::AllocationAt).
uint64_t UsmAllocationAt(const void* address);

// The allocation `id` at `address` was freed.
void ForgetUsmAllocation(const void* address, uint64_t id);

// Whether the application's callbacks of events are to run after UsmEventEnded, when a stream
// is recorded with OpenCL.Recorder.UsmHostWritesOnly.
bool FollowsUsmEventCallbacks();

// The command of an event ended, which the application's callback is to learn next: copies the
// memory the device may have written before the callback may write it (a sync point of
// UsmMemoryService). Records no command.
void UsmEventEnded();

// The layer, which gives UsmMemoryService the driver it calls and the mode of the option.
std::unique_ptr<Layer> CreateUsmMemoryLayer();

} // namespace gits::opencl
