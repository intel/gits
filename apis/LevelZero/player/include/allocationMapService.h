// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "argumentResolver.h"

#include <ze_api.h>

#include <cstddef>
#include <cstdint>
#include <map>
#include <tuple>
#include <utility>
#include <vector>

namespace gits::levelzero {

enum class AllocationKind {
  Host,
  Shared,
  Device,
  // A global variable of a module.
  Global,
  // A function of a module, of no bytes the host writes, which only its address stands for.
  Function,
  // Host memory the application did not allocate through Level Zero, such as that of malloc.
  Plain,
};

// The memory a stream names by its addresses in the process that recorded it, with the
// addresses the memory has in the player.
//
// A stored address, address hint or zero-byte use may refer to the end of a Level Zero
// allocation. A nonempty access there can instead belong to adjacent plain memory.
// The recorder keeps the bytes of plain memory that commands use, as it does not know
// how the application allocated them. The player keeps them in address space it reserves in
// windows of PLAIN_WINDOW_SIZE bytes, each byte at the offset in its window that it had in the
// recorded process, from the first command that uses it or the first update of it, whichever
// comes first in the stream: the update of plain memory that a command list uses comes before
// the command list is executed, after the command that uses it. So bytes that were next to
// each other still are, and plain memory never moves, as the commands of a command list that
// was not executed yet may point into it. The windows of bytes a command uses across the
// boundary of a window are next to each other; the player cannot replay the command if one of
// them was reserved elsewhere before, or the address space next to it is taken. A command that
// uses no bytes of plain memory no command or update used before gets the address they would
// have, which the service does not hold.
//
// The player runs the commands of a stream one after another on one thread, so the service
// takes no lock.
class AllocationMapService {
public:
  static constexpr uint64_t PLAIN_WINDOW_SIZE = uint64_t{1} << 30;

  static AllocationMapService& Get();
  AllocationMapService(const AllocationMapService&) = delete;
  AllocationMapService& operator=(const AllocationMapService&) = delete;

  // The `size` bytes at `recorded` in the stream are at `replay` in the player, of `module` for
  // a global variable or a function. Memory the service holds that overlaps them was freed in a
  // way the stream does not show; plain memory only loses the bytes they cover.
  void Add(uint64_t recorded,
           void* replay,
           size_t size,
           AllocationKind kind,
           ze_module_handle_t module = nullptr);

  // The memory that starts at `recorded` was freed. No-op for memory the service does not hold.
  void Remove(uint64_t recorded);
  // `module` was destroyed, with its global variables and functions.
  void RemoveModule(ze_module_handle_t module);

  // The address in the player of the byte at `recorded`, of which a command uses `size`
  // bytes, or UNKNOWN_BYTES; null for 0. Plain memory no command or update used before is
  // placed, which needs its size. Throws for memory the service does not hold and cannot
  // place.
  void* Use(uint64_t recorded, size_t size);

  // Where the update of the memory at `recorded` writes the first of `size` bytes. Plain memory
  // the service does not hold is placed. Throws for memory the host cannot write.
  uint8_t* UpdateTarget(uint64_t recorded, size_t size);

  // The address in the player of the byte at `recorded`, or null for memory the service does
  // not hold. Without `orEnd`, the end of an allocation is not one of its addresses.
  void* Find(uint64_t recorded, bool orEnd = true) const;

  // For each range of plain memory the service holds: the address of the stream, where the
  // player holds it and the size.
  std::vector<std::tuple<uint64_t, const void*, size_t>> PlainMemory() const;

  // Whether TranslateStoredAddress and TranslateStoredAddresses change the values they get.
  void SetTranslateStoredAddresses(bool translate);
  bool TranslatesStoredAddresses() const;

  // `value` as an address in the player if it is an address in memory allocated through Level
  // Zero, in a global variable or of a function, else `value`.
  uint64_t TranslateStoredAddress(uint64_t value) const;

  // TranslateStoredAddress of each 8-byte aligned word of the `size` bytes of `data`, which
  // were at `recorded` in the recorded process.
  void TranslateStoredAddresses(uint64_t recorded, uint8_t* data, size_t size) const;

  // The reverse of TranslateStoredAddresses: gives each 8-byte word of the `size` bytes of
  // `data`, aligned as one at `source` in the player, that TranslateStoredAddress could have
  // made the value it translated. Returns how many words changed. Adds to `ambiguous` the
  // words that are the start of one allocation and the end of another, which give different
  // recorded addresses; they get that of the start.
  size_t RecordedAddresses(uint8_t* data, size_t size, uint64_t source, size_t* ambiguous) const;

private:
  struct Allocation {
    uint8_t* Replay{};
    size_t Size{};
    AllocationKind Kind{};
    ze_module_handle_t Module{};
  };
  using Allocations = std::map<uint64_t, Allocation>;

  AllocationMapService() = default;
  ~AllocationMapService() = default;

  // Only address lookups, not byte accesses, may include a non-plain allocation's end.
  Allocations::const_iterator Containing(uint64_t recorded, bool allowEnd) const;
  // The first allocation that holds `recorded` or starts after it.
  Allocations::const_iterator FirstOverlapping(uint64_t recorded) const;
  // Memory that is not plain and holds some of the `size` bytes at `recorded`.
  Allocations::const_iterator AllocatedIn(uint64_t recorded, size_t size) const;
  // The address in the player of the window of plain memory that holds `recorded`, with the
  // windows of the `size` bytes there reserved next to it. Throws if another of them was
  // reserved elsewhere, or the address space next to it is taken.
  uint8_t* ReservePlainWindows(uint64_t recorded, size_t size);
  // Places the `size` bytes of plain memory at `recorded` and returns where they are. Where no
  // bytes would be is committed memory, as the driver may look at an address it reads nothing
  // from.
  uint8_t* PlacePlain(uint64_t recorded, size_t size);

  // An allocation by where the player holds it.
  struct Range {
    uint64_t Replay{};
    uint64_t Size{};
    uint64_t Recorded{};
  };

  Allocations m_Allocations;
  // The reserved address space of each window of plain memory, by the index of the window.
  std::map<uint64_t, uint8_t*> m_PlainWindows;
  bool m_TranslateStoredAddresses{true};
  // The allocations but the plain ones, in the order of their addresses in the player. Made
  // by RecordedAddresses, which may be called once per row of a large read; empty after a
  // change of the allocations.
  mutable std::vector<Range> m_ReplayRanges;
};

// The memory the stream allocated at `recorded` is at `replay`, `size` bytes long. Zeroes
// host and shared memory, which the recorder takes for zero when it is allocated, except
// memory that was `imported` from a Windows handle, which holds what another API wrote.
void MapAllocation(const MemoryArgument& recorded,
                   void* replay,
                   size_t size,
                   AllocationKind kind,
                   bool imported = false);

// The global variable `name` of `module` that was at `recorded`.
void MapGlobalPointer(const MemoryArgument& recorded, ze_module_handle_t module, const char* name);

// The function of `module` that was at `recorded` is at `replay`.
void MapFunctionPointer(uint64_t recorded, void* replay, ze_module_handle_t module);
// The global variables and the functions of `module`, which was destroyed.
void UnmapModule(ze_module_handle_t module);

void UnmapAllocation(const MemoryArgument& recorded);

// The device memory the stream opened at `recorded` through an IPC handle, which the player
// opened at `replay` in `context`.
void MapIpcAllocation(const MemoryArgument& recorded, ze_context_handle_t context, void* replay);

// The address in the player at which the driver is to place memory the stream asked for at
// `recorded`: where the memory there or ending there is now, or null, which leaves the place
// to the driver, for an address in no memory the service holds.
const void* AddressHint(const MemoryArgument& recorded);

} // namespace gits::levelzero
