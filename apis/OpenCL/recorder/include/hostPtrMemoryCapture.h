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

#include <memory>

// What the recorder does with the memory of the host that a buffer or an image created with
// CL_MEM_USE_HOST_PTR uses, when a stream is recorded (see hostPtrObjectService.h).
//
// The stream holds the memory as it was when the object was created. A device that shares memory
// with the host (CL_DEVICE_HOST_UNIFIED_MEMORY) may use the memory itself, and then sees what the
// host writes to it later without a command; a device that does not works on a copy the driver
// made, and sees the host's writes only through commands such as a write or a map, which the
// stream holds. In a context with a device that shares memory, the first command that uses the
// memory of an object (a kernel that takes the object, or an enqueue of a command on it) checks
// that the host did not change the memory since the object was created; if it did, the recording
// stops (see RefuseForStream): the stream would replay what the memory held before. The checks
// run before the key of the command is reserved (HOST_PTR_CAPTURE_POINTS in
// codegen/generator_recorder.py); the wrappers of maps, unmaps and image writes, written by hand,
// do the same.

namespace gits::opencl {

// The command `command` is enqueued with `kernel`, or on `memObject`, or on the `count` objects
// `memObjects`.
void CheckHostPtrOfKernel(const char* command, cl_kernel kernel);
void CheckHostPtrOf(const char* command, cl_mem memObject);
void CheckHostPtrOfEach(const char* command, cl_uint count, const cl_mem* memObjects);

// The layer, which keeps the objects created with CL_MEM_USE_HOST_PTR and the kernel arguments
// set to them.
std::unique_ptr<Layer> CreateHostPtrMemoryLayer();

} // namespace gits::opencl
