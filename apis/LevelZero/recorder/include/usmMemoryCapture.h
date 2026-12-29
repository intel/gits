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
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <span>
#include <stdexcept>
#include <utility>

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
// synchronous command queue or immediate command list. A wait for the event an append to an
// immediate command list signals, or for the fence of an execution on a command queue, tells
// that the commands before the marker after them ended, as a marker follows each of those that
// may write memory. On a regular command list, each append event covers just that append's
// writers. Queue, list and device waits cover preceding submissions to their own scope.
//
// The driver may complete a marker after the service no longer needs it, so a marker is used
// again only once it completed.
//
// Commands captured into a graph run only when it is executed. Follow their plain memory
// ranges then, as well as all tracked Level Zero allocations. An update of the mutable commands
// of a command list may change what they use, so it is refused while memory is followed.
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
  std::map<uint64_t, Reach> EventWrites;
  // The events whose signal also tells that the commands that write for the events they map to
  // ended (see UsmMemoryService::EventCovers).
  UsmMemoryService::EventCovers EventCovers;
  // Whether it is a barrier, which ends after all commands before it on its command list.
  bool Barrier{};
};

// Graphs may reach any Level Zero allocation, but only the plain buffers their copies use.
// During capture the graph handle identifies all participating lists. After capture, use
// stream keys so that destroying an old graph cannot erase a new one at the same address.
class UsmGraphMemory {
public:
  void Append(ze_graph_handle_t graph, const UsmUse& use) {
    auto& ranges = m_Captures[graph];
    ranges.Reads.insert(use.Reads.Ranges.begin(), use.Reads.Ranges.end());
    ranges.Writes.insert(use.Writes.Ranges.begin(), use.Writes.Ranges.end());
    for (const auto& [event, writes] : use.EventWrites) {
      ranges.Writes.insert(writes.Ranges.begin(), writes.Ranges.end());
    }
  }

  void End(ze_graph_handle_t graph, GITSKey key) {
    auto ranges = m_Captures.extract(graph);
    if (ranges) {
      m_Graphs[key] = std::make_shared<Ranges>(std::move(ranges.mapped()));
    }
  }

  void Instantiate(GITSKey graph, GITSKey executable) {
    if (const auto it = m_Graphs.find(graph); it != m_Graphs.end()) {
      m_Graphs[executable] = it->second;
    }
  }

  void Destroy(GITSKey key) {
    m_Graphs.erase(key);
  }

  UsmUse Use(GITSKey executable) const {
    UsmUse use;
    use.Writes.IndirectHost = true;
    use.Writes.IndirectShared = true;
    if (const auto it = m_Graphs.find(executable); it != m_Graphs.end()) {
      const auto& ranges = *it->second;
      use.Reads.Ranges.assign(ranges.Reads.begin(), ranges.Reads.end());
      use.Writes.Ranges.assign(ranges.Writes.begin(), ranges.Writes.end());
    }
    return use;
  }

private:
  struct Ranges {
    std::set<std::pair<uint64_t, uint64_t>> Reads;
    std::set<std::pair<uint64_t, uint64_t>> Writes;
  };
  std::map<ze_graph_handle_t, Ranges> m_Captures;
  std::map<GITSKey, std::shared_ptr<const Ranges>> m_Graphs;
};

// The use of the memory of `reads` and `writes` and of the memory `kernels` reach now.
UsmUse UsmUseOf(std::initializer_list<UsmRange> reads,
                std::initializer_list<UsmRange> writes,
                std::span<const ze_kernel_handle_t> kernels);
UsmUse UsmUseOfGraph(ze_executable_graph_handle_t graph);
UsmUse UsmUseOfBarrier();
UsmUse UsmUseOfLists(uint32_t count, const ze_command_list_handle_t* commandLists);

// The allocations the commands of a capture point may write, taken there and reserved for them
// (UsmMemoryService::Reserve) until the call that gives them to a device returned; dropped if it
// failed. Those another thread adds to what the commands reach afterwards, such as memory it
// makes resident, are left out: the capture point did not record what the host wrote to them.
class UsmCaptured {
public:
  UsmCaptured() = default;
  explicit UsmCaptured(UsmMemoryService::Captured captured) : m_Captured(std::move(captured)) {}
  UsmCaptured(UsmCaptured&& other) noexcept : m_Captured(std::exchange(other.m_Captured, {})) {}
  UsmCaptured& operator=(UsmCaptured&& other) noexcept {
    if (this != &other) {
      Cancel();
      m_Captured = std::exchange(other.m_Captured, {});
    }
    return *this;
  }
  UsmCaptured(const UsmCaptured&) = delete;
  UsmCaptured& operator=(const UsmCaptured&) = delete;
  ~UsmCaptured() {
    Cancel();
  }

  bool Empty() const {
    return m_Captured.Allocations.empty();
  }
  void Submitting(UsmScope scope) {
    UsmMemoryService::Get().Submitting(m_Captured, scope);
  }
  bool Written(Timeline timeline, bool supersedes, bool synchronous);

private:
  void Cancel() {
    if (!Empty()) {
      UsmMemoryService::Get().Unreserve(m_Captured);
    }
  }

  UsmMemoryService::Captured m_Captured;
};

// Only an append that submits work immediately has a mode (see UsmSubmissionMode).
UsmCaptured CaptureUsmBeforeAppend(std::optional<ze_command_queue_mode_t> submissionMode,
                                   const UsmUse& use,
                                   ze_event_handle_t signal);
// After the append succeeded: on an immediate command list, adds a marker after it, for the
// memory `captured` before it, which its event, if any, stands for as well; on another
// command list, adds `use` to what the list reaches.
void UsmAppended(ze_command_list_handle_t commandList,
                 const UsmUse& use,
                 UsmCaptured& captured,
                 ze_event_handle_t signal = nullptr);

// Before `count` command lists are executed: records what the host wrote to what they reach.
UsmCaptured CaptureUsmBeforeExecute(uint32_t count,
                                    const ze_command_list_handle_t* commandLists,
                                    ze_fence_handle_t fence);
// After they were executed on `queue`.
void UsmExecuted(ze_command_queue_handle_t queue, UsmCaptured& captured);
// The application waited for commands, or found that one ended, by the event or the fence
// `signal` if it is not null.
void UsmWaited(const void* signal = nullptr);
UsmScope UsmScopeOf(ze_command_queue_handle_t queue);
UsmScope UsmScopeOf(ze_command_list_handle_t commandList);
UsmWait UsmBeforeWait(UsmScope scope);
UsmWait UsmBeforeWait(ze_device_handle_t device);
void UsmWaited(UsmWait wait);
// Before the event or the fence `signal` is reset, signaled from the host or destroyed.
void UsmSignalReset(const void* signal);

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

// `size` bytes of host memory of `context`, or of shared memory of `device` if `shared`, were
// allocated at `allocated`. Imported memory holds what another API wrote before, which the
// player does not clear, so the recorder takes it as it is.
void UsmAllocated(void* allocated,
                  size_t size,
                  bool shared,
                  ze_context_handle_t context,
                  ze_device_handle_t device,
                  bool imported = false);
// Device memory was allocated at the `size` bytes at `allocated`.
void UsmPlaced(const void* allocated, size_t size);
// The application opened memory at `opened` in `context` through an IPC handle. Refuses host
// and shared memory, which the host of another process may write.
void UsmIpcOpened(ze_context_handle_t context, const void* opened);
// Modules, kernels and images are identified by their keys, taken before the driver call.
// Only a successful destroy forgets the object, whose handle may already be in use again.
// The application got the address of the global variable `name` of `module`, device memory
// the module holds until it is destroyed.
void UsmGlobalPlaced(ze_module_handle_t module, GITSKey key, const char* name);
// The application got the address `function` of a function of `module`, which the player
// translates where the stream holds it whole, as it does addresses of memory.
void UsmFunctionPlaced(GITSKey module, const void* function);
void UsmModuleDestroyed(GITSKey module);
// The identity of the allocation starting at `address`, including device memory, or 0 if unknown.
uint64_t UsmRangeId(const void* address);

// The allocation at an address, taken before a free once no thread reads it, and its free, which
// forgets only that allocation: another thread may get the address from the driver as soon as
// the memory is freed, before the free returns. Capture points read it again if the free failed.
class UsmAllocation {
public:
  UsmAllocation() = default;
  UsmAllocation(uint64_t address, uint64_t id, uint64_t range)
      : m_Address(address), m_Id(id), m_Range(range) {}
  UsmAllocation(UsmAllocation&& other) noexcept
      : m_Address(other.m_Address), m_Id(std::exchange(other.m_Id, 0)), m_Range(other.m_Range) {}
  UsmAllocation& operator=(UsmAllocation&& other) noexcept {
    if (this != &other) {
      Cancel();
      m_Address = other.m_Address;
      m_Id = std::exchange(other.m_Id, 0);
      m_Range = other.m_Range;
    }
    return *this;
  }
  UsmAllocation(const UsmAllocation&) = delete;
  UsmAllocation& operator=(const UsmAllocation&) = delete;
  ~UsmAllocation() {
    Cancel();
  }

  uint64_t RangeId() const {
    return m_Range;
  }

private:
  friend void UsmFreed(const void* address, UsmAllocation& allocation);

  void Cancel() {
    if (m_Id != 0) {
      UsmMemoryService::Get().NotFreed(m_Address, m_Id);
    }
  }

  uint64_t m_Address{};
  uint64_t m_Id{}; // See UsmMemoryService::AllocationAt.
  uint64_t m_Range{};
};
UsmAllocation UsmAllocationAt(const void* address);
void UsmFreed(const void* address, UsmAllocation& allocation);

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

// Before physical memory is created with `desc`: refuses host memory, which the application
// writes through the virtual addresses it maps to, and which the recorder cannot follow.
void CheckUsmPhysicalMemory(const ze_physical_mem_desc_t* desc);

// Only immediate command lists have a queue mode. A list that is `inOrder` runs its commands in
// order, so the event of a command ends after all commands before it.
void UsmCommandListCreated(ze_command_list_handle_t commandList,
                           ze_context_handle_t context,
                           ze_device_handle_t device,
                           std::optional<ze_command_queue_mode_t> mode = std::nullopt,
                           bool inOrder = false);

// Before the signal event of a command of a command list is changed: refuses it while the
// recorder follows memory, as it ties the commands that write memory to their events.
void CheckUsmSignalEventUpdate();
// Before the commands of a command list are changed so that they may use other memory: refuses it
// while the recorder follows memory, as it cannot tell which event ends the writes of the changed
// commands.
void CheckUsmCommandListMutation();
void UsmCommandListCloned(ze_command_list_handle_t commandList, ze_command_list_handle_t clone);
void UsmCommandListReset(ze_command_list_handle_t commandList);
void UsmGraphCaptureStarted();
void UsmGraphCaptureEnded(ze_graph_handle_t graph, GITSKey key);
void UsmGraphInstantiated(GITSKey graph, GITSKey executable);
void UsmGraphDestroyed(GITSKey key);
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
