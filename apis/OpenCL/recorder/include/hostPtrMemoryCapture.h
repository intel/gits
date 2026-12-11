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
#include "usmMemoryService.h"

#include <memory>

// What the recorder does with the memory of the host that a buffer or an image created with
// CL_MEM_USE_HOST_PTR uses, when a stream is recorded (see hostPtrObjectService.h).
//
// The stream holds the memory as it was when the object was created. A device that shares memory
// with the host (CL_DEVICE_HOST_UNIFIED_MEMORY) may use the memory itself, and then sees what the
// host writes to it later without a command; a device that does not works on a copy the driver
// made, and sees the host's writes only through commands such as a write or a map, which the
// stream holds, so for it the stream needs nothing more.
//
// In a context whose devices all share memory with the host, UsmMemoryService follows the memory
// as that of unified shared memory (AllocatedForMemObject): before a command that uses the
// memory, through a kernel argument set to the object or to an object that uses its memory, or
// as an object the command is enqueued on, what the host wrote since is recorded as writes of the
// queue of the command to the object (clEnqueueWriteBuffer, or clEnqueueWriteImage of the rows or
// slices that hold the bytes), which the player replays as such. They block, so that commands of
// other queues do not run before them, except on an in-order queue while a user event the
// application created is not set: a blocking write would wait for the commands of the queue,
// also for one that waits for the event the application sets only after the command; the
// commands of the queue run after the writes anyway. The update takes the keys of all its
// commands at once, so that no command of another thread comes between them. The capture points
// run before the key of the command is reserved (HOST_PTR_CAPTURE_POINTS and USM_CAPTURE_POINTS in
// codegen/generator_recorder.py); the wrappers of maps and image writes, written by hand, do the
// same. A command that only takes a pointer into the memory does not use the object, and records
// nothing of it; one that writes through such a pointer writes the memory as the host does (see
// UsmMemoryService::WrittenAt). Neither does an enqueue on no valid queue, or on a queue of
// another context than that of the object or of the kernel: it fails without using the object,
// so no capture point nor check runs for it, and the driver returns its error (see
// QueueOfContext). An unmap is no capture point, as a write of memory still mapped is not valid;
// the next command records what the host wrote. The commands that may write the
// memory, kernels and the writes, fills and copies to the object, are its writers, and the reads
// and copies from the object that do not block its readers, as in UsmMemoryService. The writes
// hold the changed pages whole, as the memory holds them before the command, also with
// OpenCL.Recorder.UsmHostWritesOnly (see UsmMemoryService).
//
// Even such a device may work on a copy, as a driver makes of an image or of memory it cannot
// use in place. Before each update, the recorder reads the bytes of the object on a queue of its
// own: if the device does not hold what the host wrote, neither does it natively, and the memory
// is no longer followed (with a warning). If it does, and the host may not write the object
// (CL_MEM_HOST_READ_ONLY, CL_MEM_HOST_NO_ACCESS), the writes would fail in the replay, and the
// recording stops (see RefuseForStream).
//
// In a context where only some devices share memory with the host, the replay of such writes would
// show them to the other devices too; the first command that uses the memory of an object checks
// that the host did not change it since the object was created, and if it did, the recording stops
// (see RefuseForStream).

namespace gits::opencl {

// The command `command` of `queue` is enqueued with `kernel`, which checks the memory of the
// objects of contexts where only some devices share memory with the host (the memory of the
// others is captured through CaptureUsmOfKernel).
void CheckHostPtrOfKernel(const char* command, cl_command_queue queue, cl_kernel kernel);
// The command `command` of `queue` is enqueued on `memObject`, or on the `count` objects
// `memObjects`.
void CaptureHostPtrOf(const char* command, cl_command_queue queue, cl_mem memObject);
void CaptureHostPtrOfEach(const char* command,
                          cl_command_queue queue,
                          cl_uint count,
                          const cl_mem* memObjects);
// The command `command` of `queue` unmaps `memObject`, which only checks the memory of an object
// of a context where only some devices share memory with the host.
void CheckHostPtrOf(const char* command, cl_command_queue queue, cl_mem memObject);

// Gives the layers the writes of `queue` that `update`, of the memory of a memory object, stands
// for (see above), at the keys it took: a UsmMemoryUpdateCommand without regions first, which
// waits for the events of the update, then a write for each region, each followed by the marker
// of where it returned if it blocks, and a UsmMemoryUpdateCommand without regions at each key
// left.
void RecordMemObjectUpdate(UsmMemoryService::Update update, cl_command_queue queue);

// Whether the calling thread is giving the layers a command of RecordMemObjectUpdate, which the
// application did not call, so that the layers of the recorder that follow memory skip it.
bool RecordsMemObjectUpdate();

// The layer, which keeps the objects created with CL_MEM_USE_HOST_PTR and the kernel arguments
// set to them.
std::unique_ptr<Layer> CreateHostPtrMemoryLayer();

} // namespace gits::opencl
