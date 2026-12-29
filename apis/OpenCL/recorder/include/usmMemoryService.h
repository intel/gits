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

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gits::opencl {

// The calls of the driver UsmMemoryService makes, and the keys it takes in the stream, which a
// test replaces.
struct UsmDriver {
  // The first of `count` new keys of commands in the stream, in a row. Without it the service
  // records no events (EventRecord), and its updates have no keys.
  std::function<uint64_t(uint64_t count)> CreateCommandKeys;
  // Whether the command of `event` ended, completed or failed; not if the driver does not
  // report its status.
  std::function<bool(cl_event)> Ended;
  // The queue of the command of `event`.
  std::function<cl_command_queue(cl_event)> QueueOf;
  // A marker that completes after the commands enqueued to `queue` so far, or null if the
  // driver refuses it.
  std::function<cl_event(cl_command_queue)> EnqueueMarker;
  std::function<void(cl_event)> RetainEvent;
  std::function<void(cl_event)> ReleaseEvent;
  // Whether the host may read the `size` bytes at `address` without a fault. Without it all
  // memory is readable.
  std::function<bool(uint64_t address, size_t size)> Readable;
  // Copies the `size` bytes of the shared allocation at `address` to `destination` through a
  // device, which moves no memory to the host; returns false if it could not, with why in
  // `failure` if it can tell. Without it such memory is left as it is.
  std::function<bool(uint64_t address, uint8_t* destination, size_t size, std::string& failure)>
      ReadThroughDevice;
  // Whether `value` is the address of a byte of memory the stream allocated, or of its end,
  // which the player translates (SvmService::TranslateAddresses). Without it no value is.
  std::function<bool(uint64_t value)> IsAddress;
};

// Keeps the host and shared memory of cl_intel_unified_shared_memory (USM) that was allocated and
// not freed since, which the host writes without a command, and finds what the host wrote to it
// before the commands through which a device may read or write it. Fine-grained shared virtual
// memory (CL_MEM_SVM_FINE_GRAIN_BUFFER), which needs no map either, is kept as shared memory.
//
// For each allocation the service keeps the hash of each page as it was last known, and the
// commands that may write it and that it has not seen ended ("pending"). The pages of a new
// allocation are taken for zero pages without reading them, which would commit them or move
// them to the host: the first capture point that reaches the allocation records each page that
// is not zero, such as memory a driver gave out again, and the player zeroes the pages of the
// replay that are not, so both start alike.
//
// Capture points (CaptureKernel, CaptureAt): before a command through which a device may read or
// write memory, the pages of the allocations it reaches whose hash changed are what the host
// wrote; the stream holds them in a UsmMemoryUpdateCommand before the command, and the hashes are
// updated. An allocation with pending commands is left as it is: these devices do not let the host
// and a device use an allocation at the same time, so the host has not written it since the
// command was enqueued.
//
// Sync points (Waited): once the commands that may write an allocation ended, its pages are
// hashed again and nothing is recorded: the device wrote them, and the device of the replay writes
// them again. The application may have learnt that a command ended from a callback of an event;
// the next update of an allocation written by a command of a queue with such a callback holds the
// events of the commands that may have written it, which the player waits for before it writes
// the memory.
//
// Readers (ReadByCommandAt): a command that does not block may read an allocation, as the source
// of a transfer, after the call returned. The host may write the rest of the allocation
// meanwhile, so a reader holds back no capture point, and its end hashes nothing again. Once a
// reader ended while the application had a callback of an event of its queue, the next update of
// the allocation waits for its event as well, so the player does not write the memory before the
// command of the replay read it.
//
// Host writes only (SetHostWritesOnly): at a sync point the service also copies the pages whose
// hash changed, and a capture point compares a changed page with the copy and records only the
// bytes that changed, so the player keeps what the device wrote next to them. An 8-byte word,
// aligned in the allocation, that changed and held or holds an address (UsmDriver::IsAddress) is
// recorded whole, as the player translates addresses only in whole words
// (SvmService::TranslateAddresses). Regions that touch are merged. The recorder
// calls Waited before the application's callback of an event runs, so what the device wrote is
// not recorded even if the callback writes the same page. Otherwise a callback is not followed,
// and the next update holds the whole pages the device and the host wrote. An allocation no
// device wrote has no copy, and its changed pages are recorded whole, as are those of memory
// objects (see below).
//
// Addresses allocated again (Placed): the player translates an address when it writes the word,
// to the allocation at that address then. Once memory is allocated where earlier memory was, a
// word the stream holds that points there may still point to the earlier memory in the replay,
// which got another address than the new one, while its bytes did not change. So the next capture
// point of each allocation also records whole each aligned word that holds an address of the
// memory allocated again, also in the pages that did not change.
//
// Events in the stream (EventRecord): the event of a pending command, which the service holds, is
// in the stream after the command, so that the player holds the same event; its key is that of
// the UsmWriterEventCommand. The application's releases of the event or of its queue do not end
// it. Once no allocation has the command pending and no update is to wait for it, the stream
// releases it. A held event takes its key when its command is enqueued, and a release when it is
// taken, after the key of an update that waits for the event.
//
// Kernels that reach an allocation only through indirect access (see below) may not use it at
// all, and the host or other threads may write it while they run, so they are not pending on it:
// capture points read it, and what the kernels wrote to it is recorded as if the host wrote it, at
// a later capture point. A capture point may then record what a kernel that still runs wrote so
// far, which the player writes again.
//
// Memory the driver protects: a driver may move a shared allocation to a device, as a whole, when
// a command that reaches it is enqueued, also a kernel with indirect access that does not use it,
// and protect it from the host, and move it back in its handler of the fault when the host
// touches it. The host may have written the memory after the last capture point that read it and
// before it was moved. The service does not read protected memory from the host, which would move
// it: a capture point reads it through a copy of a device (UsmDriver::ReadThroughDevice), after
// which the memory is "sealed" if it was protected throughout the read, and later capture points
// leave it as it is until the host touches it. Memory the host could still write when the copy
// started is not sealed: the host may have written it after the copy without a fault. Memory to
// be hashed again once its commands ended (Stale) is left as it is while it is protected, as the
// host has not touched it since. Faulted, which a handler that runs after that of the driver
// calls, hashes (and copies) memory that is to be hashed again before the access that faulted, so
// what the device wrote is not recorded; other memory keeps its hashes, by which the next capture
// point finds what the host wrote.
//
// Reservations (Reserve): the commands of an enqueue may run before the call returns, and the
// host must not touch memory a device uses: the driver would move it back, and the device would
// write a copy the host no longer sees. So a capture point reserves the memory its commands reach,
// after it read it and before the call: other capture points and sync points leave the memory
// the commands surely use as it is, and Reserve waits for the reads of it other threads started.
// The calls that follow what the commands write (WrittenByKernel, WrittenAt) drop the
// reservations, and the caller drops the others before the call returns (Unreserve). A sync point
// leaves memory as it is while it is reserved, by the call that waited or by another; the drop of
// the last reservation hashes it, before the host may write it: a later capture point would take
// what the host wrote for what a device wrote. Shared memory the commands only may use, which is
// not pending after the call, is read through a device meanwhile, so that the host writes another
// thread made to it are not lost.
//
// Frees (Freeing): capture points no longer read an allocation that is to be freed, and the free
// waits for the reads other threads started, which would read freed memory. Sync points leave it
// as it is too, so a free that failed (NotFreed) hashes what one left to be hashed again, before
// the host may write it.
//
// Reads of memory: the service reads the pages of an allocation without its lock, as a read may
// fault into the handler of a driver that waits for a thread that waits for the lock, such as
// one that runs a callback of an event. It keeps what it read only if no other thread hashed the
// allocation again meanwhile, and reads it again otherwise. An allocation that is to be hashed
// again once its commands ended stays so until a read of it is kept, so a sync point returns only
// after the pages were read. The driver may run a callback of the application in a release of an
// event, which may use the memory, so the service releases the events it stopped holding before
// it decides on a read. The driver may also run one during a read through a device, on the thread
// of the read: a reservation of that thread does not wait for the read, which is not kept then,
// and a free of that thread of the memory read stops the recording before the free. Calls in a
// callback on another thread do the same, as the driver may make the copy wait for the callback.
// In a callback (CallbackScope) the service reads nothing through a device, as the read blocks,
// which OpenCL leaves undefined there, and stops the recording instead. It reads through a device
// for one thread at a time, so a reservation in a callback during such a read waits only for reads
// from the host, which run no callback, and no two reads wait for each other.
//
// A kernel reaches the allocations its pointer arguments point into, those of its lists of
// CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL and CL_KERNEL_EXEC_INFO_SVM_PTRS, which it surely uses, and
// all host or all shared allocations if CL_KERNEL_EXEC_INFO_INDIRECT_HOST_ACCESS_INTEL or
// CL_KERNEL_EXEC_INFO_INDIRECT_SHARED_ACCESS_INTEL is set, through indirect access. Kernels are
// known by their keys.
//
// Memory of memory objects (AllocatedForMemObject): the memory of the host a memory object was
// created with (CL_MEM_USE_HOST_PTR) on devices that share memory with the host is kept as an
// allocation of the object, whose pages are hashed at once, as the stream holds them when the
// object is created. Its updates name the object (Update::MemObject), which the stream writes
// to on a queue, so only the capture points that have one reach it. It is no memory of the
// stream at an address: Contains, AllocationAt and the indirect accesses of kernels leave it out.
// A command that writes through a pointer into it, such as a read into the memory, writes it as
// the host does, which the replay does not, so WrittenAt leaves it out unless the command writes
// the object: the next capture point records what the command wrote. A sync point of a writer of
// the object before that capture point keeps the hashes then, so that capture point records the
// changed pages, what the writer wrote as well; it stops the recording if the command does not
// block, as it may still write (WrittenThroughPointer).
// It has no copy even with host writes only, and its changed pages are recorded whole: such
// memory is often large and written whole by each kernel, and copying it at each sync point
// would take several times as long as hashing it.
//
// Large allocations are hashed on all cores, about twice as fast as on one: an application that
// waits after each kernel has its memory hashed twice per kernel, after the kernel and before the
// next one, which takes about 35 ms per GiB each on a system with a UHD 770 (i9-14900K).
class UsmMemoryService {
public:
  // Constructed by the first call that asks for it and never destroyed: other threads may
  // still use it when the process exits. Without SetDriver it calls no driver.
  static UsmMemoryService& Get();

  explicit UsmMemoryService(UsmDriver driver = {}) : m_Driver(std::move(driver)) {}
  UsmMemoryService(const UsmMemoryService&) = delete;
  UsmMemoryService& operator=(const UsmMemoryService&) = delete;

  // The bytes of a page, by which the memory is compared.
  static constexpr size_t PAGE_SIZE = 4096;

  void SetDriver(UsmDriver driver);

  // Records only the bytes the host wrote if `enabled` (see above), with copies of at most
  // `limit` bytes in all; otherwise the pages that hold them.
  void SetHostWritesOnly(bool enabled, size_t limit);

  // Why the service could not tell the bytes the host wrote from those a device wrote, once it
  // could not; the next update may hold what a device wrote.
  std::optional<std::string> Failure();
  // Fails the service with `why`, unless it failed already.
  void Fail(std::string why);

  // The calling thread runs a callback of the application while one is alive (see above). Its
  // faults are the application's, also during a read of the service through a device.
  class CallbackScope {
  public:
    CallbackScope();
    ~CallbackScope();
    CallbackScope(const CallbackScope&) = delete;
    CallbackScope& operator=(const CallbackScope&) = delete;

    // Whether the calling thread is in such a callback.
    static bool Active();

  private:
    bool m_InService{};
  };

  // Whether an allocation is kept, which spares the callers any work without one. Takes no lock.
  bool HasAllocations() const;

  // `size` bytes of host memory, or of shared memory if `shared`, were allocated at `address`
  // (see above). An allocation of the bytes before is forgotten, as in SvmService. Returns the
  // identity of the allocation (see AllocationAt), which `published` is given first, under the
  // lock, before other threads may find the allocation; it takes no lock but its own.
  uint64_t Allocated(uint64_t address,
                     size_t size,
                     bool shared,
                     const std::function<void(uint64_t)>& published = {});

  // Memory of the stream of another kind, such as device memory or coarse-grained shared virtual
  // memory, was allocated at the `size` bytes at `address` (see above). Allocated calls it too.
  void Placed(uint64_t address, size_t size);

  // The `size` bytes at `address` are the memory of the memory object `memObject` (see above).
  // Returns the identity of the allocation, for Freed, or 0, keeping nothing, if the bytes
  // overlap a kept allocation.
  uint64_t AllocatedForMemObject(uint64_t address, size_t size, GITSKey memObject);

  // The memory at `address` was freed. No-op for an address at which no allocation starts.
  void Freed(uint64_t address);

  // The identity of the allocation that starts at `address`, or 0 if none does. A later
  // allocation at the same address has another identity.
  uint64_t AllocationAt(uint64_t address);

  // The allocation that starts at `address` is to be freed (see above). Returns its identity once
  // no thread reads it, or 0 if none starts there. Throws std::runtime_error if the calling thread
  // reads it, from a callback the driver runs during the read.
  uint64_t Freeing(uint64_t address);
  // The free of the allocation `id` at `address` failed.
  void NotFreed(uint64_t address, uint64_t id);

  // The allocation `id` at `address` was freed. No-op if another allocation starts there now,
  // which another thread may have got from the driver as soon as the memory was freed.
  void Freed(uint64_t address, uint64_t id);

  // Whether the byte at `address` is in an allocation.
  bool Contains(uint64_t address);

  // The argument `index` of `kernel` was set to the address `address`, or to a value that is no
  // address (Cleared).
  void SetKernelArg(GITSKey kernel, uint32_t index, uint64_t address);
  void ClearKernelArg(GITSKey kernel, uint32_t index);
  // The list of addresses of CL_KERNEL_EXEC_INFO_USM_PTRS_INTEL or
  // CL_KERNEL_EXEC_INFO_SVM_PTRS, `name`, of `kernel` is `addresses`.
  void SetKernelPointers(GITSKey kernel, cl_kernel_exec_info name, std::vector<uint64_t> addresses);
  // Whether `kernel` may reach all host allocations, or all shared allocations, without an
  // address of them.
  void SetIndirectAccess(GITSKey kernel, bool shared, bool enabled);
  // `clone` is a copy of `kernel`, its arguments and what is set by clSetKernelExecInfo.
  void CloneKernel(GITSKey kernel, GITSKey clone);
  void RemoveKernel(GITSKey kernel);

  // What the host wrote to an allocation.
  struct Update {
    // The key of the command in the stream (see UsmDriver::CreateCommandKeys).
    uint64_t Key{};
    // Of the memory of a memory object, the keys of the commands after the first that write the
    // update, two for each region, which follow Key so that no command of another thread comes
    // between them in the stream.
    std::vector<uint64_t> MoreKeys;
    uint64_t Address{};
    // The memory object of the memory, 0 for unified shared memory (see above).
    GITSKey MemObject{};
    // The events, by their keys in the stream, of the commands that may have written the memory
    // too (see above).
    std::vector<uint64_t> Events;
    struct Region {
      uint64_t Offset{};
      std::vector<uint8_t> Data;
    };
    std::vector<Region> Regions;
  };

  // The updates of the allocations `kernel` reaches, and of the allocation the byte at
  // `address` is in, at a capture point. An allocation with no changed page has none. The
  // memory of memory objects is left out unless `memObjects`.
  std::vector<Update> CaptureKernel(GITSKey kernel, bool memObjects = false);
  std::vector<Update> CaptureAt(uint64_t address, bool memObjects = false);

  // An allocation by its address and identity (see AllocationAt), and whether the commands surely
  // use it, not only through indirect access.
  struct CapturedAllocation {
    uint64_t Address{};
    uint64_t Id{};
    bool Surely{};
  };
  using Captured = std::vector<CapturedAllocation>;
  // The allocations `kernel` reaches now, or the allocation the byte at `address` is in, without
  // the memory of memory objects. Taken at a capture point before CaptureKernel or CaptureAt, it
  // holds none that the capture point did not read.
  Captured ResolveKernel(GITSKey kernel);
  Captured ResolveAt(uint64_t address);

  // The commands of a capture point, which reach the `captured` allocations, are to be enqueued
  // (see above). Returns once no other thread reads them.
  void Reserve(const Captured& captured);
  // The call that reserved the `captured` allocations returns, and no call that follows what its
  // commands write dropped them: the call failed, or its commands do not write them. Hashes again
  // those a sync point left as they were while they were reserved (see above).
  void Unreserve(const Captured& captured);

  // A command of `queue`, whose key is `queueKey`, that may write the allocations `kernel`
  // surely uses, or the allocation at `address`, was enqueued; the `reserved` allocations are
  // reserved no longer (see above). `event` is the event of the command, or null if the
  // application asked for none; the service then enqueues a marker after the command. If
  // `ended`, the command ended before the call returned, as a blocking one does. The memory of
  // memory objects is left out of WrittenAt unless `memObjects`, for a command that writes the
  // object (see above). Returns false if the driver refused the marker.
  bool WrittenByKernel(GITSKey kernel,
                       cl_command_queue queue,
                       GITSKey queueKey,
                       cl_event event,
                       bool ended,
                       const Captured& reserved = {});
  bool WrittenAt(uint64_t address,
                 cl_command_queue queue,
                 GITSKey queueKey,
                 cl_event event,
                 bool ended,
                 bool memObjects = false,
                 const Captured& reserved = {});

  // A command wrote, through a pointer, to the memory at `address` what it read from the memory
  // at `source`, 0 for none; `ended` if it ended before the call returned, as a blocking one
  // does. Into the memory of a memory object it writes as the host does (see above), which a sync
  // point that takes the memory as its writers left it would hide: the sync point keeps the
  // hashes instead, or, if the command did not end, the recording stops (Failure), unless a
  // capture point recorded the memory before. A command that reads the same allocation, as a
  // read of an object into its own memory, writes back what the writers left, and is left out.
  void WrittenThroughPointer(uint64_t address, uint64_t source, bool ended);

  // A command of `queue`, whose key is `queueKey`, that does not block and reads the allocation
  // at `address`, was enqueued (see Readers above). `event` is as for WrittenAt. Returns false if
  // the driver refused the marker.
  bool ReadByCommandAt(uint64_t address, cl_command_queue queue, GITSKey queueKey, cl_event event);

  // A UsmWriterEventCommand the stream holds (see above).
  struct EventRecord {
    // The key of the command, which names the event it holds.
    uint64_t Key{};
    // The key of the command whose event this one releases; 0 for one that holds an event.
    uint64_t Released{};
    // The queue of the command that may write the memory, and its event that the application
    // asked for, or null if the service enqueued a marker.
    GITSKey QueueKey{};
    cl_event Event{};
  };

  // The held events recorded since the last call, and the releases if `releases`, in the order
  // of their keys; each has to reach the stream. A release takes its key here, so take none
  // between a blocking call and the marker of where it returned: the player gives the command
  // of the call to the layers at the marker.
  std::vector<EventRecord> TakeEventRecords(bool releases);

  // The application set a callback of `event`.
  void CallbackSet(cl_event event);

  // A sync point: the application waited for commands, or found one ended.
  void Waited();

  // An access of the host to the memory at `address` faulted, and the handler of the driver made
  // the memory readable (see above). Returns whether the address is in an allocation that was
  // hashed again. Does nothing on a thread that is in the service, whose own access faulted.
  // Hashes without the lock, and keeps the hashes only if the allocation was neither replaced
  // nor hashed again meanwhile. With host writes only, an access it could not take the lock for
  // is a failure once a later call finds it in a shared allocation that was to be hashed again.
  bool Faulted(uint64_t address);

private:
  class Lock;

  struct PendingCommand {
    cl_command_queue Queue{};
    // The key of the event in the stream, 0 if it is not there.
    uint64_t Kept{};
    // The event, which the service holds (m_Events).
    cl_event Event{};
    // Whether the application set a callback of an event of the queue.
    bool Callback{};
  };

  struct Allocation {
    size_t Size{};
    bool Shared{};
    // See AllocatedForMemObject; 0 for unified shared memory.
    GITSKey MemObject{};
    // See AllocationAt.
    uint64_t Id{};
    std::vector<uint64_t> Hashes;
    // With host writes only, the Size bytes of the pages of Hashes once a device may have written
    // the allocation; null before.
    std::unique_ptr<uint8_t[]> Copy;
    // Counts the changes of Hashes, and the faults of the host in the allocation, which a read
    // checks after it hashed without the lock.
    uint64_t Generation{};
    // Whether the commands that may have written the allocation ended since it was last hashed,
    // so that it is to be hashed again rather than compared (see above).
    bool Stale{};
    // Whether a read through a device found the bytes of Hashes in the protected memory, which
    // the host has not touched since (see above).
    bool Sealed{};
    // The capture points that reserved the allocation (see Reserve), whose commands surely use it
    // or only may use it.
    size_t Reserved{};
    size_t MaybeReserved{};
    // Whether it is being freed (see Freeing).
    bool Freeing{};
    // The reads of its memory without the lock, from the host or through a device.
    size_t Reads{};
    // Whether a command wrote through a pointer to the memory of a memory object what it read
    // from other memory since a capture point last recorded it, and whether such a command did
    // not end before its call returned (see WrittenThroughPointer).
    bool PointerWritten{};
    bool PointerWriteRunning{};
    // The number of times memory was allocated again (m_Reused) that its words were checked for.
    uint64_t Reused{};
    std::vector<PendingCommand> Pending;
    // The keys in the stream of the events of the commands that ended while the application had
    // a callback of an event of their queues, which may have written the memory: the next update
    // waits for these events (Update::Events).
    std::vector<uint64_t> WriterEventKeys;
    // The commands that may still read the allocation (see Readers above), and the keys of the
    // events of those that ended while the application had a callback of an event of their
    // queues, which the next update waits for too.
    std::vector<PendingCommand> Readers;
    std::vector<uint64_t> ReaderEventKeys;
  };

  struct KernelReach {
    std::map<uint32_t, uint64_t> Args;
    std::vector<uint64_t> UsmPointers;
    std::vector<uint64_t> SvmPointers;
    bool IndirectHost{};
    bool IndirectShared{};
  };

  // The reference the service holds to an event, for all its pending commands and the polls
  // that ask the driver about it without the lock.
  struct HeldEvent {
    size_t Uses{};
    // Whether a poll found the command of the event ended.
    bool Ended{};
  };

  // The pages of an allocation, read without the lock (see above).
  struct PageRead {
    uint64_t Address{};
    uint64_t Id{};
    uint64_t Generation{};
    size_t Size{};
    // Whether the allocation is hashed again (Stale) rather than compared.
    bool Rehash{};
    // Whether the allocation had a copy.
    bool Copied{};
    // Whether the memory is read through a device, by ReadThroughDevice, and whether that failed.
    bool ThroughDevice{};
    // Whether the memory was protected when the read started: only then can the host not have
    // written it without a fault since the copy, and the read seal it (see Sealed).
    bool Protected{};
    std::function<bool(uint64_t, uint8_t*, size_t, std::string&)> ReadThroughDevice;
    // Why the read through a device failed, if it did.
    std::string Failure;
    // The memory allocated again that the words of a compared allocation are checked for, and
    // the number of times memory was allocated again then (see Allocation::Reused).
    std::vector<std::pair<uint64_t, uint64_t>> Reused;
    uint64_t ReusedCount{};
    // The hashes of the pages as they were known, then as they were read.
    std::vector<uint64_t> Hashes;
    // A first copy of the allocation, into which all its pages are read.
    std::unique_ptr<uint8_t[]> Copy;
    // The pages whose hash changed, and their bytes, unless they make up Regions.
    std::vector<size_t> Changed;
    std::vector<uint8_t> Bytes;
    // The changed pages of an allocation without a copy that is compared.
    std::vector<Update::Region> Regions;
  };

  using Allocations = std::map<uint64_t, Allocation>;
  // The allocations a command reaches, found again after the lock was released.
  using Reach = std::function<std::vector<Allocations::iterator>()>;

  Allocations::iterator FindLocked(uint64_t address);
  void PlacedLocked(uint64_t address, size_t size);
  // The allocation the byte at `address` is in, if any.
  std::vector<Allocations::iterator> AllocationLocked(uint64_t address);
  // `allocations`, without the memory of memory objects unless `memObjects`.
  static std::vector<Allocations::iterator> MemObjectsIf(
      bool memObjects, std::vector<Allocations::iterator> allocations);
  // What `kernel` reaches, or if `surelyOnly` only what it surely uses (see above).
  std::vector<Allocations::iterator> ReachLocked(GITSKey kernel, bool surelyOnly = false);
  // The allocations `reach` reaches, as a capture point resolves them (see ResolveKernel), which
  // it surely uses if `surely` does too.
  Captured ResolveLocked(const std::vector<Allocations::iterator>& reach,
                         const std::vector<Allocations::iterator>& surely);
  // Those of `captured` that are still kept.
  std::vector<Allocations::iterator> FindCapturedLocked(const Captured& captured);
  // Drops the reservations of `captured`, as Unreserve does. May unlock `lock` meanwhile.
  void UnreserveLocked(Lock& lock, const Captured& captured);
  std::vector<Update> Capture(const Reach& reach);
  // Hashes the allocation `id` at `address` again if it is Stale, otherwise, if `capture`, adds
  // what the host wrote to it to `updates`. Reads its pages without the lock.
  void Read(Lock& lock, uint64_t address, uint64_t id, bool capture, std::vector<Update>& updates);
  // Reads the pages of `read` without the lock.
  void ReadPages(Lock& lock, PageRead& read);
  // A read of the allocation `id` at `address` without the lock ended.
  void EndReadLocked(uint64_t address, uint64_t id);
  // If no device may have written `allocation` since it was hashed, what a fault of the host in
  // it changes the host wrote: unseals it and changes its Generation, and returns true.
  static bool HostFaultedLocked(Allocation& allocation);
  // Keeps `read`, adding an update to `updates`; returns false if another thread hashed the
  // allocation again since the read started, or if it is to be compared after a rehash that kept
  // the hashes.
  bool KeepReadLocked(PageRead& read, std::vector<Update>& updates);
  // Whether the hashes of `allocation` take its memory as its writers left it: not if a command
  // wrote through a pointer into it since the last capture point (WrittenThroughPointer), whose
  // pages the next capture point records then. Records the failure if such a command may still
  // write.
  bool RehashedLocked(Allocation& allocation);
  bool Written(const Reach& reach,
               cl_command_queue queue,
               GITSKey queueKey,
               cl_event event,
               bool ended,
               const Captured& reserved);
  // The event the service holds for a command of `queue` that does not block: a reference to
  // `event`, or a marker it enqueues after the command if `event` is null. Null if the driver
  // refused the marker. Calls the driver without the lock.
  cl_event HoldCommandEvent(Lock& lock, cl_command_queue queue, cl_event event);
  // Drops the `commands` that a poll found ended, adding the keys of the events of those with a
  // callback to `callbackKeys` and releasing the others.
  void DropEndedLocked(std::vector<PendingCommand>& commands, std::vector<uint64_t>& callbackKeys);
  // Drops and releases the `commands` of `queue`, for which a marker stands from now on; returns
  // whether one of them had a callback.
  bool DropQueueLocked(std::vector<PendingCommand>& commands, cl_command_queue queue);
  // The command of `event`, for which the service took a reference, may write `allocations`.
  // A marker the service enqueued stands for the earlier commands of `queue`.
  void WrittenLocked(const std::vector<Allocations::iterator>& allocations,
                     cl_command_queue queue,
                     GITSKey queueKey,
                     cl_event event,
                     bool marker);
  // The events of the commands pending for or reading `allocations`, or any allocation, that
  // no poll found ended yet, each with a use that keeps it until Poll.
  std::vector<cl_event> PinLocked(const std::vector<Allocations::iterator>& allocations);
  std::vector<cl_event> PinAllLocked();
  // Asks the driver without the lock whether the commands of the `pinned` events ended; returns
  // whether it released the lock, which invalidates the iterators of m_Allocations.
  bool Poll(Lock& lock, const std::vector<cl_event>& pinned);
  // `uses` uses of `event`, to which the service took a reference.
  void HoldLocked(cl_event event, size_t uses);
  // One use of `event` ended; the service releases it after the last one (m_Unreferenced).
  void DropLocked(cl_event event);
  // Records that the stream holds the event of a command of `queueKey`, `event`, or null for a
  // marker, for `uses` pending commands; returns its key, 0 without CreateCommandKeys.
  uint64_t KeepLocked(GITSKey queueKey, cl_event event, size_t uses);
  // One use of the event `kept` ended; records its release after the last one.
  void ReleaseKeptLocked(uint64_t kept);
  // Drops the commands of `allocation` that a poll found ended; returns whether some were left.
  bool PollLocked(Allocation& allocation);
  bool ReadableLocked(uint64_t address, const Allocation& allocation) const;
  // The reads of the allocation at `address` of identity `id` that a reservation or free of the
  // calling thread does not wait for (see above).
  size_t UnwaitedReadsLocked(uint64_t address, uint64_t id) const;
  // Memory for a copy of `size` bytes, the spare copy if it has the size, which counts at once;
  // null, and the failure recorded, if it does not fit or there is no memory.
  std::unique_ptr<uint8_t[]> TakeCopyLocked(size_t size);
  // Whether a copy of `size` bytes more fits into the limit; records the failure otherwise.
  bool CopyFitsLocked(size_t size);
  // Records that there is no memory for a copy of `size` bytes.
  void NoMemoryLocked(size_t size);
  // `copy` of `size` bytes, if any, becomes the spare copy (m_Spare).
  void KeepSpareLocked(std::unique_ptr<uint8_t[]> copy, size_t size);
  // The accesses Faulted could not take the lock for that are in shared allocations are
  // failures (see Faulted).
  void CheckMissedFaultsLocked();
  void ReleasePending(Allocation& allocation);
  Allocations::iterator EraseLocked(Allocations::iterator allocation);

  UsmDriver m_Driver;
  mutable std::mutex m_Mutex;
  Allocations m_Allocations;
  // The size of m_Allocations, which HasAllocations reads without the lock.
  std::atomic<size_t> m_Count{0};
  std::unordered_map<GITSKey, KernelReach> m_Kernels;
  // The uses of each event in the stream: the pending commands and readers, and the entries of
  // WriterEventKeys and ReaderEventKeys.
  std::unordered_map<uint64_t, size_t> m_KeptUses;
  std::vector<EventRecord> m_Kept;
  // The events whose release is to be recorded.
  std::vector<uint64_t> m_Released;
  uint64_t m_LastId{};
  // The memory ever allocated, the end of each run of bytes by its start.
  std::map<uint64_t, uint64_t> m_Placed;
  // The memory allocated again, from where to where, after m_ReusedBase earlier ones. The oldest
  // are merged into one run that holds them all, which keeps the list short.
  std::vector<std::pair<uint64_t, uint64_t>> m_Reused;
  uint64_t m_ReusedBase{};
  std::unordered_map<cl_event, HeldEvent> m_Events;
  // The events the service no longer holds, which it releases once it released the lock.
  std::vector<cl_event> m_Unreferenced;
  // Read by Faulted without the lock.
  std::atomic<bool> m_HostWritesOnly{false};
  size_t m_CopyLimit{};
  // The bytes of the copies of all allocations, the spare one and those Faulted makes.
  size_t m_CopyBytes{};
  // The copy Faulted replaced last, into which the next one of the same size copies, which
  // spares it new memory.
  std::unique_ptr<uint8_t[]> m_Spare;
  size_t m_SpareSize{};
  std::optional<std::string> m_Failure;
  // Signalled when the last read of an allocation without the lock ended, and when a read
  // through a device ended.
  std::condition_variable m_ReadsEnded;
  // The address and identity of the allocation read through a device, while one is.
  std::optional<std::pair<uint64_t, uint64_t>> m_ReadingThroughDevice;
  // The addresses of the accesses Faulted could not take m_Mutex for, each with whether it found
  // the allocation to be hashed again, the allocations, by their addresses and identities,
  // whose read then did not end, and the copies it made for them, which become spare ones. The
  // lock of these is held for no other call.
  std::mutex m_MissedMutex;
  std::vector<std::pair<uint64_t, bool>> m_MissedFaults;
  std::vector<std::pair<uint64_t, uint64_t>> m_MissedReads;
  std::vector<std::pair<std::unique_ptr<uint8_t[]>, size_t>> m_MissedCopies;
};

// Whether `value`, what clGetEventInfo returned for CL_EVENT_COMMAND_EXECUTION_STATUS, tells the
// application that the command ended: CL_COMPLETE, or an error, which ends an event. Another
// status, or no value, tells it nothing.
bool StatusTellsEnd(const InfoQueryArgument& value);

} // namespace gits::opencl
