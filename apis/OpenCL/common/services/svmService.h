// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <utility>
#include <vector>

namespace gits::opencl {

// The shared virtual memory (SVM) that clSVMAlloc allocated and the unified shared memory that
// clDeviceMemAllocINTEL, clHostMemAllocINTEL and clSharedMemAllocINTEL allocated, which were not
// freed since, by the address the allocation returned when the stream was recorded, and the
// address it returned in the replay. A command takes an address anywhere in such memory; the
// player passes the address at the same offset in the memory of the replay. The recorder keeps
// the memory a stream records at the addresses the application got, both recorded and replayed,
// which tells an address in it from one in the memory of the host.
//
// An address is the start of one allocation only: a driver gives the address of freed memory
// to a later allocation. A queued free (clEnqueueSVMFree without a callback) frees the memory
// when the command completed, and the commands before it use the memory until then, so the
// allocations it frees are forgotten then (FreedWhenComplete). An allocation whose memory in the
// replay a later allocation got was freed as well, also if the later one has another address in
// the stream.
class SvmService {
public:
  // Constructed by the first call that asks for it and never destroyed: other threads may
  // still use it when the process exits.
  static SvmService& Get();
  SvmService(const SvmService&) = delete;
  SvmService& operator=(const SvmService&) = delete;

  // clSVMAlloc or an allocation of unified shared memory allocated `size` bytes at `recorded`,
  // which are at `replayed` in the replay.
  // An allocation of the bytes before is forgotten: the driver gave them out again, so it was
  // freed, also if the free that freed it has not been seen to complete.
  void Allocated(uint64_t recorded, uint64_t size, void* replayed);

  // The memory at `recorded` was freed. No-op for an address at which no memory starts.
  void Freed(uint64_t recorded);

  // The identity of the allocation that starts at `recorded`, or 0 if none does. A later
  // allocation at the same address has another identity.
  uint64_t AllocationAt(uint64_t recorded);

  // The allocation `id` at `recorded` was freed. No-op if another allocation starts there now,
  // which another thread may have got from the driver as soon as the memory was freed.
  void Freed(uint64_t recorded, uint64_t id);

  // The allocations a queued free frees, each by its address and identity (AllocationAt).
  using Allocations = std::vector<std::pair<uint64_t, uint64_t>>;

  // Forgets `allocations`, which the queued free whose event is `event` frees, when the event
  // completed, through `setEventCallback` (clSetEventCallback). A free that ended with an error
  // freed nothing. Without an event, or if the driver refuses the callback, the allocations are
  // known until a later allocation at their addresses replaces them, as nothing tells when the
  // free completes.
  template <typename SetEventCallback>
  void FreedWhenComplete(SetEventCallback setEventCallback,
                         cl_event event,
                         Allocations allocations) {
    if (event == nullptr) {
      return;
    }
    auto* queuedFree = new Allocations(std::move(allocations));
    if (setEventCallback(event, CL_COMPLETE, &ForgetQueuedFree, queuedFree) != CL_SUCCESS) {
      delete queuedFree;
    }
  }

  // Whether any memory is kept, which spares the callers of TranslateAddresses work without.
  bool HasAllocations();

  // The address in the replay of the byte at `recorded`, or null if the address is in no
  // memory that was allocated and not freed since.
  void* Find(uint64_t recorded);

  // As Find, also for the address just after such memory, which a command may take as the end
  // of an array. An address that is also the start of other memory is taken for that start.
  void* FindIncludingEnd(uint64_t recorded);

  // The `size` bytes at `data` are written to `destination`. If that is in the memory of the
  // replay, the application may have stored addresses in the memory there, which kernels
  // follow: each word as wide as an address and aligned as one at `destination` that is an
  // address in memory of the stream, or at its end (FindIncludingEnd), gets the address in the
  // replay. A number that has the
  // bytes of such an address is taken for one. Returns how many words changed.
  //
  // A word that is the start of one allocation and the end of another, which do not adjoin in
  // the replay, may be either address; it is taken for the start and counted in `ambiguous`.
  size_t TranslateAddresses(uint8_t* data,
                            size_t size,
                            const void* destination,
                            size_t* ambiguous = nullptr);

  // As TranslateAddresses for the `size` bytes of a value that is in no memory, such as the
  // value of a kernel argument: the words are aligned from the start of the value, as the
  // kernel receives it.
  size_t TranslateValueAddresses(uint8_t* data, size_t size, size_t* ambiguous = nullptr);

  // The inverse of TranslateAddresses for the `size` bytes at `data`, read from `source`: each
  // word as wide as an address and aligned as one at `source` that is an address in memory of
  // the replay, or at its end, gets the address of the stream. Returns how many words changed.
  // A word that is the start of one allocation and the end of another, which do not adjoin in
  // the stream, is taken for the start and counted in `ambiguous`.
  size_t RecordedAddresses(uint8_t* data,
                           size_t size,
                           const void* source,
                           size_t* ambiguous = nullptr);

private:
  SvmService() = default;
  ~SvmService() = default;

  void* FindLocked(uint64_t recorded) const;
  void* FindIncludingEndLocked(uint64_t recorded) const;
  // Whether `recorded` is the start of one allocation and the end of another that do not adjoin
  // in the replay.
  bool StartsOneAndEndsAnotherLocked(uint64_t recorded) const;
  // The translation of TranslateAddresses for the words from the byte `first` of `data` on.
  size_t TranslateWordsLocked(uint8_t* data, size_t size, size_t first, size_t* ambiguous) const;

  // The callback of FreedWhenComplete, given the Allocations it made.
  static void CL_CALLBACK ForgetQueuedFree(cl_event event, cl_int status, void* queuedFree);

  struct Allocation {
    uint64_t Size{};
    void* Replayed{};
    uint64_t Id{};
  };
  using ByReplayed = std::map<uintptr_t, std::map<uint64_t, Allocation>::iterator>;
  // The allocation that holds the byte at `replayed` in the replay, or the end of
  // m_ByReplayed if none does.
  ByReplayed::const_iterator FindReplayedLocked(uint64_t replayed) const;

  // Forgets `allocation`, also in m_ByReplayed. Returns the allocation after it.
  std::map<uint64_t, Allocation>::iterator EraseLocked(
      std::map<uint64_t, Allocation>::iterator allocation);

  std::mutex m_Mutex;
  std::map<uint64_t, Allocation> m_Allocations;
  // Each allocation of m_Allocations by the address at which it starts in the replay.
  ByReplayed m_ByReplayed;
  uint64_t m_LastId{};
};

} // namespace gits::opencl
