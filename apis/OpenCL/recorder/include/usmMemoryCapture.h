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
#include <string>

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

// The memory the capture points of a call read, which they reserved for the commands of the call
// (UsmMemoryService::Reserve) until the layer of CreateUsmMemoryLayer follows what the commands
// write, or until the reservation is destroyed, as when the call failed. A wrapper keeps one: the
// driver may run a callback of the application during the call, whose calls keep their own, and
// the layer follows only those of the call it is given.
class [[nodiscard]] UsmReservation {
public:
  UsmReservation();
  ~UsmReservation();
  UsmReservation(const UsmReservation&) = delete;
  UsmReservation& operator=(const UsmReservation&) = delete;
};

// The memory `kernel` reaches, and the allocation the byte at `address` is in, for a command of
// `queue`. Without a queue the memory of memory objects is left out (see
// UsmMemoryService::AllocatedForMemObject), whose updates the stream writes on the queue; a
// command that only takes a pointer into such memory passes none, as it does not use the object,
// which may belong to another context. They are left out as well for a kernel of another context
// than that of `queue`, whose enqueue fails (see QueueOfContext). The wrapper keeps what they
// return until its call returned.
UsmReservation CaptureUsmOfKernel(cl_kernel kernel, cl_command_queue queue = nullptr);
UsmReservation CaptureUsmAt(const void* address, cl_command_queue queue = nullptr);
// The memory a copy reads at `source` and writes at `destination`, which the call reserves
// together; neither may be memory of a memory object.
UsmReservation CaptureUsmOfCopy(void* destination, const void* source);

// Whether the driver reports `context` as the context of `queue`. An enqueue on a queue of
// another context, or on no valid queue, fails without using memory objects, so its capture
// point leaves what the host wrote to their memory to the next command that uses them, the
// checks of hostPtrMemoryCapture.h leave them to it as well, and the driver returns its error to
// the application. Every capture point and check of memory objects before an enqueue asks this.
bool QueueOfContext(cl_command_queue queue, cl_context context);

// Why the recorder cannot read shared memory through `device`, or nothing if it can; the device is
// asked once, again only if the query failed. A read through the device reports it in place of
// the copy.
std::string DeviceReadRefusal(cl_device_id device);

// Copies the `size` bytes at `source` on `queue` of `context` of `platform` into host memory of
// USM, and then to `destination`. Returns why it could not, or nothing if it did. The copy blocks,
// so the host memory is freed without clMemBlockingFreeINTEL, which may also wait for commands of
// other threads that wait for the caller.
std::string CopyThroughHostMemory(cl_platform_id platform,
                                  cl_context context,
                                  cl_command_queue queue,
                                  const void* source,
                                  uint8_t* destination,
                                  size_t size);

// A command `command` of `queue`, whose key is `queueKey`, that may write the memory at
// `address` of a memory object (see UsmMemoryService::WrittenAt) was enqueued, with the event
// `event` or none, and returned once it ended if `blocking`.
void UsmWrittenAt(const char* command,
                  uint64_t address,
                  cl_command_queue queue,
                  GITSKey queueKey,
                  cl_event event,
                  bool blocking);

// A command `command` of `queue`, whose key is `queueKey`, that does not block and reads the
// memory at `address` of a memory object (see UsmMemoryService::ReadByCommandAt) was enqueued,
// with the event `event` or none.
void UsmReadByCommandAt(const char* command,
                        uint64_t address,
                        cl_command_queue queue,
                        GITSKey queueKey,
                        cl_event event);

// For the command `command`, which creates a memory object with `flags` from the memory at
// `hostPtr`: the memory is captured if the command copies it. An object that uses host or shared
// memory (CL_MEM_USE_HOST_PTR) would be written by the host without a command and by the device
// without the memory being reached; the recording stops (see RefuseForStream).
void CaptureUsmOfMemObject(const char* command, cl_mem_flags flags, const void* hostPtr);

// Keeps the memory `allocated` of `size` bytes and of the type `type`, which an allocation of
// `context` and `device` returned (see svmService.h); host or shared memory is kept by
// UsmMemoryService when a stream is recorded, which does not touch it, and reads shared memory
// the driver protects through `device`, or the first device of `context` if it is null.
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

// Keeps the shared virtual memory `allocated` of `size` bytes and `flags` of `context` (see
// svmService.h). When a stream is recorded, fine-grained memory (CL_MEM_SVM_FINE_GRAIN_BUFFER),
// which the host writes without a command as shared memory of USM, is kept as such; of other
// memory UsmMemoryService::Placed learns the addresses.
void KeepSvmAllocation(cl_context context, void* allocated, size_t size, cl_svm_mem_flags flags);

// Waits for the commands of `events`, which clGetEventInfo reported complete: a query of a status
// is not a host synchronization point, so what the commands wrote may not be in the host memory
// yet. In a callback of the application, which the recorder follows (FollowsApplicationCallbacks)
// and where OpenCL leaves a wait undefined, it returns CL_SUCCESS at once.
cl_int CL_API_CALL WaitForCompletedCommands(cl_uint count, const cl_event* events);

// Whether the byte at `address` is in memory whose host writes the capture points record, which
// a command that copies the memory the host wrote need not hold.
bool KeepsHostWritesAt(const void* address);

// The identity of the allocation that starts at `address`, taken before a free, once no other
// thread reads it (see UsmMemoryService::Freeing).
uint64_t UsmFreeing(const void* address);
// The free of the allocation `id` at `address` failed.
void UsmNotFreed(const void* address, uint64_t id);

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
