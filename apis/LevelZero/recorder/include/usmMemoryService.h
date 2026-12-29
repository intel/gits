// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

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

namespace gits::levelzero {

// A marker GITS added after commands that may write memory, which completes once they ended
// (see usmMemoryCapture.h). Opaque to the service.
using Marker = void*;

// What a marker follows: an immediate command list or a command queue. Opaque to the
// service.
using Timeline = uint64_t;

// Queue and immediate list identities share a sequence, independent of reused driver handles.
struct UsmScope {
  uint64_t QueueOrList{};
  uint64_t Device{};
};

// The position of a submission or a wait just before the driver call. A queue/list wait
// matches that identity only; a device wait has no queue/list identity.
struct UsmWait {
  UsmScope Scope;
  uint64_t Through{};

  bool Covers(const UsmWait& submission) const {
    if (submission.Through == 0 || submission.Through > Through) {
      return false;
    }
    return Scope.QueueOrList ? Scope.QueueOrList == submission.Scope.QueueOrList
                             : Scope.Device && Scope.Device == submission.Scope.Device;
  }
};

// The calls of the driver UsmMemoryService makes, and the keys it takes in the stream, which a
// test replaces.
struct UsmDriver {
  // A new key of a command in the stream. Without it updates have no keys.
  std::function<uint64_t()> CreateCommandKey;
  // A marker after the commands given to `timeline` so far, or null if the driver refuses it.
  std::function<Marker(Timeline)> AddMarker;
  // Whether the commands before `marker` ended.
  std::function<bool(Marker)> Ended;
  // The service no longer needs `marker`.
  std::function<void(Marker)> ReleaseMarker;
  // Whether the host may read the `size` bytes at `address` without a fault. Without it all
  // memory is readable.
  std::function<bool(uint64_t address, size_t size)> Readable;
  // Copies the `size` bytes of the shared allocation at `address`, which the host cannot read,
  // to `destination` through a device, which moves no memory; returns false if it could not.
  // Without it such memory is left as it is.
  std::function<bool(uint64_t address, uint8_t* destination, size_t size)> ReadThroughDevice;
  // Whether `value` is the address of a byte of memory the stream allocated, or of its end,
  // which the player translates. Without it no value is.
  std::function<bool(uint64_t value)> IsAddress;
};

// What a command may read or write of the memory the service keeps: the allocations the bytes at
// Addresses are in, those that share bytes with Ranges, from the first address to the end, all
// host or all shared allocations if a kernel accesses them indirectly
// (zeKernelSetIndirectAccess), and if Resident, those with bytes made resident on a device
// (zeContextMakeMemoryResident), which any kernel may access through addresses it reads.
struct Reach {
  std::vector<uint64_t> Addresses;
  std::vector<std::pair<uint64_t, uint64_t>> Ranges;
  bool IndirectHost{};
  bool IndirectShared{};
  bool Resident{};

  void Add(const Reach& other) {
    Addresses.insert(Addresses.end(), other.Addresses.begin(), other.Addresses.end());
    Ranges.insert(Ranges.end(), other.Ranges.begin(), other.Ranges.end());
    IndirectHost = IndirectHost || other.IndirectHost;
    IndirectShared = IndirectShared || other.IndirectShared;
    Resident = Resident || other.Resident;
  }
  bool Empty() const {
    return Addresses.empty() && Ranges.empty() && !IndirectHost && !IndirectShared && !Resident;
  }
};

// Keeps the host and shared memory that was allocated and not freed since, which the host writes
// without a command, and finds what the host wrote to it before the commands through which a
// device may read or write it.
//
// For each allocation the service keeps the hash of each page as it was last known, and the
// markers of the commands that may write it and that it has not seen ended ("pending"). The
// pages of a new allocation are taken for zero pages without reading them, which would commit
// them or move them to the host: the first capture point that reaches the allocation records
// each page that is not zero, such as memory a driver gave out again, and the player zeroes the
// pages of the replay that are not, so both start alike.
//
// Capture points (Capture): before a command through which a device may read or write memory,
// the pages of the allocations it reaches whose hash changed are what the host wrote; the stream
// holds them in a MemoryUpdateCommand before the command, and the hashes are updated. An
// allocation with pending commands is left as it is: the application cannot know that they
// ended, so the host has not written it since they were given to the device.
//
// Sync points (Waited): once the commands that may write an allocation ended, its pages are
// hashed again and copied, and nothing is recorded: the device wrote them, and the device of the
// replay writes them again. A capture point compares a changed page with the copy and records
// only the bytes that changed, so the player keeps what the device wrote next to them. An 8-byte
// word, aligned in the address space, that changed and held or holds an address
// (UsmDriver::IsAddress) is recorded whole, also one across pages, as the player translates
// addresses only in whole words. Regions that touch are merged. An allocation no device wrote
// has no copy, and its changed pages are recorded whole, with the words they share with the
// pages next to them. A command that ended without the application waiting for it
// is found ended at the next capture point, which hashes the allocation again instead: Level
// Zero tells the application of an end only through the commands that wait, so the host has not
// written the memory since. A wait for an event or a fence of the application that the commands
// signal once they ended (Written) may return before their marker completed, and the host may
// write the memory as soon as it returned: such a wait is a sync point of those commands also
// while their marker has not completed.
//
// Commands that reach an allocation only through indirect access or residency (Reach) are
// pending on it as well, as the service cannot tell what they wrote from what the host wrote.
// The host is taken not to write memory that commands that did not end yet may use: what it
// writes to such memory before the application waited for them is not recorded.
//
// Addresses allocated again (Placed): the player translates an address when it writes the word,
// to the allocation at that address then. Once memory is allocated where earlier memory was, a
// word the stream holds that points there may still point to the earlier memory in the replay,
// which got another address than the new one, while its bytes did not change. So the next capture
// point of each allocation also records whole each aligned word that holds an address of the
// memory allocated again, also in the pages that did not change.
//
// Memory the driver protects: shared memory may be moved to a device and protected from the host
// also when no command uses it, and moved back when the host touches it. The host may have
// written the memory after the last capture point that read it and before it was moved. The
// service does not read protected memory from the host, which would move it: a
// capture point reads it through a copy of a device (UsmDriver::ReadThroughDevice), after which
// the memory is "sealed", and later capture points leave it as it is until the host touches it.
// Memory to be hashed again once its commands ended (Stale) is left as it is while it is
// protected, as the host has not touched it since. Faulted, which a handler that runs after that
// of the driver calls, hashes and copies memory that is to be hashed again before the access that
// faulted, so what the device wrote is not recorded; other memory keeps its hashes, by which the
// next capture point finds what the host wrote.
//
// Reservations (Reserve): the commands a call gives to a device may run before the call returns,
// and the host must not touch memory a device uses: the driver would move it back, and the device
// would write a copy the host no longer sees. So a capture point reserves the memory its commands
// may write, after it read it and before the call: other capture points and sync points leave it
// as it is, and Reserve waits for the reads of it other threads started. Written turns the
// reservations into pending commands, and Unreserve drops them if the call failed.
//
// Reads of memory: the service reads the pages of an allocation without its lock, as a read may
// fault into the handler of a driver that waits for a thread that waits for the lock. It keeps
// what it read only if no other thread hashed the allocation again meanwhile, and reads it again
// otherwise. An allocation that is to be hashed again once its commands ended stays so until a
// read of it is kept, so a sync point returns only after the pages were read.
//
// A kernel reaches the allocations its arguments of the size of an address point into, all host
// or all shared allocations if it accesses them indirectly, and the allocations with bytes made
// resident, on any device, at the capture point (Reach::Resident). Kernels are known by their
// handles, which the recorder forgets when the application destroys them.
//
// Host memory the application did not allocate through Level Zero, such as that of malloc,
// which a copy may read or write (PlainUsed): the service keeps the bytes commands use as
// allocations of their own ("fragments"), apart from each other, which it never forgets, as it
// does not see the memory freed. Neither does it know what the memory held, so the first capture
// point records the pages of a fragment whole, also those that are zero. A fragment a later
// command uses that the host can no longer read wholly was freed and is replaced by those of
// the bytes the command uses; the host cannot have written the bytes that are gone. One that
// reaches past the bytes a later command uses, and that neither commands nor other threads use,
// is split so that a capture point reads only its bytes: the application may have freed the
// rest. The pieces keep the saved bytes of device writes. A capture point that reads all the
// pieces of an aligned address records the word whole even across fragments. Kernels reach no
// fragment: the recorder refuses devices whose kernels may access such memory.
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

  // The copies of all allocations take at most `limit` bytes.
  void SetCopyLimit(size_t limit);

  // Why the service could not tell the bytes the host wrote from those a device wrote, once it
  // could not; the next update may hold what a device wrote.
  std::optional<std::string> Failure();

  // Whether an allocation is kept, which spares the callers any work without one. Takes no lock.
  bool HasAllocations() const;

  // `size` bytes of host memory, or of shared memory if `shared`, were allocated at `address`
  // (see above). An allocation of the bytes before is forgotten. The pages of a new allocation
  // are taken for zero pages, unless it `holdsData` already, which the service then hashes.
  void Allocated(uint64_t address, size_t size, bool shared, bool holdsData = false);

  // Memory of the stream of another kind, such as device memory, was allocated at the `size`
  // bytes at `address` (see above). Allocated calls it too.
  void Placed(uint64_t address, size_t size);

  // A command uses the `size` bytes at `address` of host memory the application did not
  // allocate through Level Zero (see above). The bytes no fragment holds become fragments, and
  // the fragments that reach past them are split.
  void PlainUsed(uint64_t address, size_t size);

  // The identity of the allocation that starts at `address`, or 0 if none does. A later
  // allocation at the same address has another identity.
  uint64_t AllocationAt(uint64_t address);

  // The allocation that starts at `address` is to be freed, so capture points no longer read
  // it. Returns its identity once no thread reads it, or 0 if none starts there.
  uint64_t Freeing(uint64_t address);
  // The free of the allocation `id` at `address` failed.
  void NotFreed(uint64_t address, uint64_t id);

  // The allocation `id` at `address` was freed. No-op if another allocation starts there now,
  // which another thread may have got from the driver as soon as the memory was freed.
  void Freed(uint64_t address, uint64_t id);

  // Whether the byte at `address` is in an allocation.
  bool Contains(uint64_t address);

  // The argument `index` of `kernel` was set to `value`, which may be an address, or to a value
  // of another size (Cleared).
  void SetKernelArg(uint64_t kernel, uint32_t index, uint64_t value);
  void ClearKernelArg(uint64_t kernel, uint32_t index);
  // Whether `kernel` may reach all host allocations, and all shared allocations, without an
  // address of them.
  void SetIndirectAccess(uint64_t kernel, bool host, bool shared);
  void RemoveKernel(uint64_t kernel);
  // What `kernel` reaches with its arguments now.
  Reach KernelReach(uint64_t kernel);

  // The `size` bytes at `address` were made resident on a device, or evicted (see Reach). Only
  // the bytes of the allocations kept then count, until they are freed.
  void MadeResident(uint64_t address, size_t size);
  void Evicted(uint64_t address, size_t size);

  // What the host wrote to an allocation.
  struct Update {
    // The key of the command in the stream (see UsmDriver::CreateCommandKey).
    uint64_t Key{};
    uint64_t Address{};
    // `Size` bytes at an offset from the start of the allocation, the next ones of Data.
    struct Region {
      uint64_t Offset{};
      uint64_t Size{};
    };
    std::vector<Region> Regions;
    // The bytes of the regions, one region after another (see MemoryUpdateCommand).
    std::vector<uint8_t> Data;
  };

  // The updates of the allocations `reach` reaches, at a capture point. An allocation with no
  // changed byte has none.
  std::vector<Update> Capture(const Reach& reach);

  // An allocation by its address and identity (see AllocationAt).
  struct CapturedAllocation {
    uint64_t Address{};
    uint64_t Id{};
    // An append of a regular list may finish before other writes of this submission.
    uint64_t Event{};
  };
  // The events whose signal also tells that the commands that write for the events they map to
  // ended: a barrier of a regular list ends after all commands before it.
  using EventCovers = std::map<uint64_t, std::vector<uint64_t>>;
  struct Captured {
    std::vector<CapturedAllocation> Allocations;
    EventCovers Covers;
    std::vector<uint64_t> Signals;
    // Nonzero from Reserve until cancellation or transfer to the submitted commands.
    uint64_t Submission{};
    // Whether Resolve holds its allocations (see Allocation::Resolved) until Reserve.
    bool Pinned{};
  };
  // One entry per allocation per writer group (unsignaled or grouped by append event).
  // Taken at a capture point before Capture, it holds none
  // that the capture point did not read, such as memory made resident by another thread since.
  Captured Resolve(const Reach& reach,
                   const std::map<uint64_t, Reach>& eventWrites = {},
                   const EventCovers& covers = {});

  // The commands of a capture point, which may write the `captured` allocations, are to be given
  // to a device (see above). Register their event or fence before the driver can signal it.
  // Returns once no other thread reads the allocations.
  void Reserve(Captured& captured, uint64_t signal = 0);
  // The capture point ends without reserving: a read failed, or it has nothing to submit.
  void Unresolve(Captured& captured);
  // Called immediately before entering the driver, after any wait for the submission lock.
  void Submitting(const Captured& captured, UsmScope scope);
  UsmWait BeforeWait(UsmScope scope);
  // The call that was to give the commands failed.
  void Unreserve(Captured& captured);

  // Commands that may write the `captured` allocations, which Reserve reserved for them, were
  // given to `timeline`. If `ended`, they ended before the call returned, as on a synchronous
  // queue. Otherwise the service adds a marker after them; if `supersedes`, a marker of the
  // timeline also completes after all commands given to it before, so that it stands for their
  // markers too. Returns false if the driver refused the marker. An allocation freed since
  // is left out.
  bool Written(Captured& captured, Timeline timeline, bool supersedes, bool ended);
  // The same for the allocations `reach` reaches now, which it reserves first.
  bool Written(
      const Reach& reach, Timeline timeline, bool supersedes, bool ended, uint64_t signal = 0);

  // A sync point: the application waited for commands, or found one ended, by the event or the
  // fence `signal` if it is not 0 (see above).
  void Waited(uint64_t signal = 0, UsmWait wait = {});
  // The event or the fence `signal` was reset or signaled from the host, or is to be destroyed,
  // so it no longer tells that the commands Written gave it to ended.
  void SignalReset(uint64_t signal);

  // An access of the host to the memory at `address` faulted, and the handler of the driver made
  // the memory readable (see above). Returns whether the address is in a shared allocation that
  // was hashed again. Does nothing on a thread that is in the service, whose own access faulted.
  // Hashes without the lock, and keeps the hashes only if the allocation was neither replaced
  // nor hashed again meanwhile. An access it could not take the lock for is a failure once a
  // later call finds it in a shared allocation that was to be hashed again.
  bool Faulted(uint64_t address);

private:
  class Lock;

  struct Writer {
    uint64_t Submission{};
    uint64_t Event{};
  };
  struct PendingCommand {
    Timeline OnTimeline{};
    // The marker after the command, which the service holds (m_Markers).
    Marker EndMarker{};
    Writer Source;
  };

  struct Allocation {
    size_t Size{};
    bool Shared{};
    // Whether it is a fragment (see PlainUsed).
    bool Plain{};
    // See AllocationAt.
    uint64_t Id{};
    std::vector<uint64_t> Hashes;
    // The Size bytes of the pages of Hashes once a device may have written the allocation;
    // null before.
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
    // The capture points that reserved the allocation (see Reserve).
    std::vector<Writer> Reservations;
    // The capture points that resolved the allocation and did not reserve it yet. A fragment they
    // hold is not split, so that their identity stays valid for Reserve.
    size_t Resolved{};
    // Whether it is being freed (see Freeing).
    bool Freeing{};
    // The reads of its memory without the lock, from the host or through a device.
    size_t Readers{};
    // The number of times memory was allocated again (m_Reused) that its words were checked for.
    uint64_t Reused{};
    std::vector<PendingCommand> Pending;
  };

  struct KernelArgs {
    std::map<uint32_t, uint64_t> Values;
    bool IndirectHost{};
    bool IndirectShared{};
  };

  // The uses the service has of a marker, for all its pending commands and the polls that ask
  // the driver about it without the lock.
  struct HeldMarker {
    size_t Uses{};
    UsmWait Submitted;
    // Whether a poll found the commands before the marker ended.
    bool Ended{};
    // Whether the application waited for an event or a fence that its commands signal, so that
    // they ended, though the marker may not have completed yet (see Waited).
    bool Covered{};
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
    // Whether the memory is protected and read through a device, by ReadThroughDevice, and
    // whether that failed.
    bool ThroughDevice{};
    std::function<bool(uint64_t, uint8_t*, size_t)> ReadThroughDevice;
    bool Failed{};
    // Whether reading the memory faulted or threw, so that the pages are not known.
    bool Interrupted{};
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
    // The changed pages of an allocation without a copy that is compared, as the regions and
    // bytes of an update.
    Update Pages;
    // Compare incomplete aligned words with other plain fragments. Without a saved copy,
    // keep the bytes at both edges even on unchanged pages.
    bool SplitEdges{};
    uint8_t First[sizeof(uint64_t)]{};
    uint8_t Last[sizeof(uint64_t)]{};
  };

  // Bytes known before a partial update, which cannot translate the word on its own.
  struct PlainWord {
    uint64_t Before{};
    uint64_t SavedMask{};
    bool Changed{};
    uint64_t ReusedFrom{UINT64_MAX};
  };
  // Pieces of a word collected from the fragments successfully compared at one capture point.
  struct SplitWord : PlainWord {
    uint64_t Now{};
    size_t Bytes{};
    size_t FirstUpdate{};
    std::vector<size_t> Updates;
  };
  struct SplitWords {
    std::map<uint64_t, SplitWord> Words;
    std::vector<Update> Updates;
  };

  using Allocations = std::map<uint64_t, Allocation>;
  using Reached = std::vector<Allocations::iterator>;

  Allocations::iterator FindLocked(uint64_t address);
  // The allocation `id` that starts at `address`, or the end if none does.
  Allocations::iterator FindIdLocked(uint64_t address, uint64_t id);
  static void UnpinLocked(Allocations::iterator allocation);
  // The first allocation that holds `address` or starts after it.
  Allocations::iterator FirstOverlappingLocked(uint64_t address);
  bool SplitPlainLocked(Allocations::iterator fragment, uint64_t begin, uint64_t end);
  void PlacedLocked(uint64_t address, size_t size);
  Reached ReachLocked(const Reach& reach);
  // The distinct allocations still reserved by this submission, excluding ones freed or
  // already completed through append events.
  Reached FindCapturedLocked(const Captured& captured);
  // Hashes the allocation `id` at `address` again if it is Stale, otherwise, if `words`, adds
  // what the host wrote to it to `updates`. Reads its pages without the lock.
  void Read(
      Lock& lock, uint64_t address, uint64_t id, SplitWords* words, std::vector<Update>& updates);
  // Reads the pages of `read` without the lock.
  void ReadPages(Lock& lock, PageRead& read);
  static void ReadPageBytes(PageRead& read);
  // A read of the allocation `id` at `address` without the lock ended.
  void EndReadLocked(uint64_t address, uint64_t id);
  void UnreserveLocked(Captured& captured,
                       const Reached& allocations,
                       Marker marker = nullptr,
                       Timeline timeline = 0,
                       bool supersedes = false);
  void CompleteEventLocked(uint64_t submission, uint64_t event);
  // Keeps `read`, adding an update to `updates`; returns false if another thread hashed the
  // allocation again since the read started.
  bool KeepReadLocked(PageRead& read, SplitWords* words, std::vector<Update>& updates);
  void FinishSplitWordsLocked(SplitWords& words, std::vector<Update>& updates);
  void ForgetSplitWordsLocked(uint64_t address, size_t size);
  // Reads the allocations of `stale`, by their addresses and identities, without recording.
  void Rehash(Lock& lock, const std::vector<std::pair<uint64_t, uint64_t>>& stale);
  // The markers of the commands pending for `allocations`, or any allocation, that no poll found
  // ended yet, each with a use that keeps it until Poll.
  std::vector<Marker> PinLocked(const Reached& allocations);
  std::vector<Marker> PinAllLocked();
  // Asks the driver without the lock whether the commands before the `pinned` markers ended;
  // returns whether it released the lock, which invalidates the iterators of m_Allocations.
  bool Poll(Lock& lock, const std::vector<Marker>& pinned);
  // Drops the commands of `allocation` that a poll found ended, or that the application waited
  // for; returns whether some were left.
  bool PollLocked(Allocation& allocation);
  // Drops the marker `signal` stands for, if any (see m_Signals).
  void ForgetSignalLocked(uint64_t signal);
  // One use of `marker` ended; the service releases it after the last one (m_Unreferenced).
  void DropLocked(Marker marker);
  // The number of times memory was allocated again (see m_Reused).
  uint64_t ReusedCountLocked() const;
  bool ReadableLocked(uint64_t address, const Allocation& allocation) const;
  // Memory for a copy of `size` bytes, the spare copy if it has the size, which counts at once;
  // null, and the failure recorded, if it does not fit or there is no memory.
  std::unique_ptr<uint8_t[]> TakeCopyLocked(size_t size);
  // Whether a copy of `size` bytes more fits into the limit; records the failure otherwise.
  bool CopyFitsLocked(size_t size);
  // Records `message` as the failure unless there is one already.
  void FailLocked(std::string message);
  // Records that there is no memory for a copy of `size` bytes.
  void NoMemoryLocked(size_t size);
  // `copy` of `size` bytes, if any, becomes the spare copy (m_Spare).
  void KeepSpareLocked(std::unique_ptr<uint8_t[]> copy, size_t size);
  // The accesses Faulted could not take the lock for that are in shared allocations are
  // failures (see Faulted).
  void CheckMissedFaultsLocked();
  Allocations::iterator EraseLocked(Allocations::iterator allocation);

  UsmDriver m_Driver;
  mutable std::mutex m_Mutex;
  Allocations m_Allocations;
  // The size of m_Allocations, which HasAllocations reads without the lock.
  std::atomic<size_t> m_Count{0};
  // Split words updated only in part, and addresses in fragments without a saved copy.
  std::unordered_map<uint64_t, PlainWord> m_PlainWords;
  std::unordered_map<uint64_t, KernelArgs> m_Kernels;
  // The bytes of allocations made resident and not evicted since, the end of each run by its
  // start.
  std::map<uint64_t, uint64_t> m_Resident;
  uint64_t m_LastId{};
  // The memory ever allocated, the end of each run of bytes by its start.
  std::map<uint64_t, uint64_t> m_Placed;
  // The memory allocated again, from where to where, after m_ReusedBase earlier ones. The oldest
  // are merged into one run that holds them all, which keeps the list short.
  std::vector<std::pair<uint64_t, uint64_t>> m_Reused;
  uint64_t m_ReusedBase{};
  std::unordered_map<Marker, HeldMarker> m_Markers;
  // An event or fence starts with a reservation. Its marker is held from submission until a
  // wait or poll observes completion, or the application resets the signal.
  struct SignalState {
    uint64_t Submission{};
    bool Partial{};
    // The events whose writers of the submission also ended when this one was signaled.
    std::vector<uint64_t> Covers;
    Marker EndMarker{};
  };
  uint64_t m_LastSubmission{};
  uint64_t m_LastStarted{};
  std::unordered_map<uint64_t, UsmWait> m_InFlight;
  std::unordered_map<uint64_t, SignalState> m_Signals;
  std::condition_variable m_SubmissionFinished;
  // The markers the service no longer holds, which it releases once it released the lock.
  std::vector<Marker> m_Unreferenced;
  size_t m_CopyLimit{SIZE_MAX};
  // The bytes of the copies of all allocations, the spare one and those Faulted makes.
  size_t m_CopyBytes{};
  // The copy Faulted replaced last, into which the next one of the same size copies, which
  // spares it new memory.
  std::unique_ptr<uint8_t[]> m_Spare;
  size_t m_SpareSize{};
  std::optional<std::string> m_Failure;
  // Signalled when the last read of an allocation without the lock ended.
  std::condition_variable m_ReadsEnded;
  // The addresses of the accesses Faulted could not take m_Mutex for, each with whether it found
  // the allocation to be hashed again, the allocations, by their addresses and identities,
  // whose read then did not end, and the copies it made for them, which become spare ones. The
  // lock of these is held for no other call.
  std::mutex m_MissedMutex;
  std::vector<std::pair<uint64_t, bool>> m_MissedFaults;
  std::vector<std::pair<uint64_t, uint64_t>> m_MissedReads;
  std::vector<std::pair<std::unique_ptr<uint8_t[]>, size_t>> m_MissedCopies;
};

} // namespace gits::levelzero
