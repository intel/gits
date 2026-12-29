// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "usmMemoryService.h"
#include "zeTypes.h"

#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <span>
#include <stdexcept>

// What the recorder does with host and shared memory, which the host writes without a command,
// when a stream is recorded (see usmMemoryService.h). The wrappers of the commands call these
// functions (MEMORY_USES and MEMORY_HOOKS in codegen/generator_recorder.py), only when
// RecordingEnabled().
//
// A device reads a command of an immediate command list when it is appended, and one of
// another command list when the list is executed. So the capture point of an append to an
// immediate command list is the append, and an append to another command list only adds what
// the command reaches to the list, whose execution is the capture point of all of it. What a
// kernel reaches is taken when it is appended, as Level Zero takes the arguments of a kernel
// then.
//
// After commands that may write the memory, the recorder adds a marker of its own, which it
// polls to learn that they ended: a barrier that signals an event on an immediate command
// list, and on a command queue a command list of no commands executed with a fence. A marker
// changes nothing the application sees, and the stream does not hold it. The events and fences
// of the application cannot be polled, as the application may reset and reuse them.
//
// The points at which the application learns that commands ended are the commands that wait
// (WAITING_COMMANDS in codegen/generator_recorder.py), and the return of a call of a
// synchronous command queue or immediate command list.
//
// Commands appended while a command list captures them into a graph do not run; appending a
// graph may use any memory. An update of the commands of a mutable command list may change
// the arguments of its kernels, so the list may use any memory from then on.
//
// A copy may also read or write host memory the application did not allocate through Level
// Zero, such as that of malloc, which the recorder follows by the bytes the copy uses (see
// UsmMemoryService::PlainUsed), with the same capture and sync points.

namespace gits::levelzero {

// The bytes a command uses at an address. The Size of an address that may only be in memory
// allocated through Level Zero, which is followed as a whole, is 0.
struct UsmRange {
  const void* Address{};
  size_t Size{};
};

// The Size of bytes of host memory the application did not allocate through Level Zero that the
// recorder cannot tell, which it refuses.
constexpr size_t USM_UNKNOWN_SIZE = SIZE_MAX;

// The bytes of `region` of the memory at `address`, with `pitch` bytes in a row and
// `slicePitch` in a slice.
UsmRange UsmRegionRange(const void* address,
                        const ze_copy_region_t* region,
                        uint32_t pitch,
                        uint32_t slicePitch);

// The bytes of the host memory at `address` that a copy between it and `region` of `image` uses,
// with rows `rowPitch` bytes apart and slices `slicePitch` bytes apart (see ImageHostBytes).
UsmRange UsmImageRange(const void* address,
                       ze_image_handle_t image,
                       const ze_image_region_t* region,
                       uint32_t rowPitch,
                       uint32_t slicePitch);

// What an append reads and writes: Writes holds what its kernels reach.
struct UsmUse {
  Reach Reads;
  Reach Writes;
};

// The use of the memory of `reads` and `writes` and of the memory `kernels` reach now, or of any
// memory if `everything`.
UsmUse UsmUseOf(std::initializer_list<UsmRange> reads,
                std::initializer_list<UsmRange> writes,
                std::span<const ze_kernel_handle_t> kernels,
                bool everything);

// The allocations the commands of a capture point may write, taken there. Those another thread
// adds to what the commands reach afterwards, such as memory it makes resident, are left out:
// the capture point did not record what the host wrote to them.
using UsmCaptured = UsmMemoryService::Captured;

// Before an append of `use` to `commandList`: on an immediate command list, records what the
// host wrote to the memory.
UsmCaptured CaptureUsmBeforeAppend(ze_command_list_handle_t commandList, const UsmUse& use);
// After the append succeeded: on an immediate command list, adds a marker after it, for the
// memory `captured` before it; on another command list, adds `use` to what the list reaches.
void UsmAppended(ze_command_list_handle_t commandList,
                 const UsmUse& use,
                 const UsmCaptured& captured);

// Before `count` command lists are executed: records what the host wrote to what they reach.
UsmCaptured CaptureUsmBeforeExecute(uint32_t count, const ze_command_list_handle_t* commandLists);
// After they were executed on `queue`.
void UsmExecuted(ze_command_queue_handle_t queue, const UsmCaptured& captured);
// The same for command lists appended to the immediate command list `immediate`.
UsmCaptured CaptureUsmBeforeAppendLists(ze_command_list_handle_t immediate,
                                        uint32_t count,
                                        const ze_command_list_handle_t* commandLists);
void UsmAppendedLists(ze_command_list_handle_t immediate,
                      uint32_t count,
                      const ze_command_list_handle_t* commandLists,
                      const UsmCaptured& captured);

// The application waited for commands, or found that one ended.
void UsmWaited();

// Without an associated device a shared allocation may be used by any cross-device capable
// device in the context. A single device's properties cannot establish safety in that case.
inline void CheckUsmSharedAccess(ze_device_handle_t device,
                                 ze_pfnDeviceGetMemoryAccessProperties_t query) {
  if (device == nullptr) {
    throw std::runtime_error(
        "zeMemAllocShared did not specify a device. The Level Zero recorder cannot verify "
        "concurrent access for all devices sharing this allocation. Record with an explicit "
        "device that does not support concurrent access.");
  }
  ze_device_memory_access_properties_t properties{
      ZE_STRUCTURE_TYPE_DEVICE_MEMORY_ACCESS_PROPERTIES};
  if (!query || query(device, &properties) != ZE_RESULT_SUCCESS) {
    throw std::runtime_error(
        "zeDeviceGetMemoryAccessProperties failed. The Level Zero recorder cannot determine "
        "whether the host and device may access the memory of zeMemAllocShared concurrently.");
  }
  constexpr auto concurrent =
      ZE_MEMORY_ACCESS_CAP_FLAG_CONCURRENT | ZE_MEMORY_ACCESS_CAP_FLAG_CONCURRENT_ATOMIC;
  if ((properties.sharedSingleDeviceAllocCapabilities & concurrent) != 0) {
    throw std::runtime_error(
        "The device supports concurrent host and kernel access to zeMemAllocShared memory. "
        "The Level Zero recorder cannot distinguish host writes from device writes.");
  }
}

// `size` bytes of host memory, or of shared memory of `device` if `shared`, were allocated at
// `allocated`.
void UsmAllocated(void* allocated, size_t size, bool shared, ze_device_handle_t device);
// Device memory was allocated at the `size` bytes at `allocated`.
void UsmPlaced(const void* allocated, size_t size);
// Modules, kernels and images are identified by their keys, taken before the driver call.
// Only a successful destroy forgets the object, whose handle may already be in use again.
// The application got the address of the global variable `name` of `module`, device memory
// the module holds until it is destroyed.
void UsmGlobalPlaced(ze_module_handle_t module, GITSKey key, const char* name);
// The application got the address `function` of a function of `module`, which the player
// translates where the stream holds it whole, as it does addresses of memory.
void UsmFunctionPlaced(GITSKey module, const void* function);
void UsmModuleDestroyed(GITSKey module);
// The identities of the allocation at `address`, taken before a free, and its free, which
// forgets only that allocation: another thread may get the address from the driver as soon as
// the memory is freed, before the free returns.
struct UsmAllocation {
  uint64_t Id{}; // See UsmMemoryService::AllocationAt.
  uint64_t Range{};
};
UsmAllocation UsmAllocationAt(const void* address);
void UsmFreed(const void* address, const UsmAllocation& allocation);

// The argument `index` of `kernel` was set to the `size` bytes at `value`.
void UsmKernelArgSet(GITSKey kernel, uint32_t index, size_t size, const void* value);
void UsmKernelIndirectAccess(GITSKey kernel, ze_kernel_indirect_access_flags_t flags);
void UsmKernelDestroyed(GITSKey kernel);
// The `size` bytes at `address` were made resident on a device, which all kernels may then
// access, or evicted.
void UsmMadeResident(const void* address, size_t size);
void UsmEvicted(const void* address, size_t size);

// The image or image view `image` was created with `desc`, or destroyed.
void UsmImageCreated(ze_image_handle_t image, const ze_image_desc_t* desc, GITSKey key);
void UsmImageDestroyed(ze_image_handle_t image, GITSKey key);

// Before a command list or queue for `device` is created: refuses a device whose kernels may
// access host memory the application did not allocate through Level Zero, which the recorder
// cannot follow.
void CheckUsmDevice(ze_device_handle_t device);

// Only immediate command lists have a queue mode.
void UsmCommandListCreated(ze_command_list_handle_t commandList,
                           ze_context_handle_t context,
                           std::optional<ze_command_queue_mode_t> mode = std::nullopt);
void UsmCommandListCloned(ze_command_list_handle_t commandList, ze_command_list_handle_t clone);
void UsmCommandListReset(ze_command_list_handle_t commandList);
void UsmCommandListMutated(ze_command_list_handle_t commandList);
// `commandList` started capturing its commands into a graph if `capturing`, or stopped.
void UsmGraphCapture(ze_command_list_handle_t commandList, bool capturing);
// Take the identity before destruction. On success forget only that list, since the driver
// may already have given its handle to another thread.
uint64_t UsmCommandListId(ze_command_list_handle_t commandList);
void UsmCommandListDestroyed(ze_command_list_handle_t commandList, uint64_t id);

// `queue` was created in `context` for `device` and the group of queues `ordinal`.
void UsmQueueCreated(ze_command_queue_handle_t queue,
                     ze_context_handle_t context,
                     ze_device_handle_t device,
                     uint32_t ordinal,
                     ze_command_queue_mode_t mode);
// Release the recorder's driver objects before destroying their owner. On success forget only
// the queue, or the queues and command lists of the context, seen before the call. On failure
// they keep their state and the recorder creates new driver objects as needed.
uint64_t UsmBeforeQueueDestroy(ze_command_queue_handle_t queue);
void UsmQueueDestroyed(ze_command_queue_handle_t queue, uint64_t id);
uint64_t UsmBeforeContextDestroy(ze_context_handle_t context);
void UsmContextDestroyed(ze_context_handle_t context, uint64_t lastId);

// No submission for a regular list, graph capture or an untracked queue. Default mode may
// block, but unlike synchronous mode it does not guarantee completion on return.
std::optional<ze_command_queue_mode_t> UsmSubmissionMode(ze_command_queue_handle_t queue);
std::optional<ze_command_queue_mode_t> UsmSubmissionMode(ze_command_list_handle_t commandList);

} // namespace gits::levelzero
