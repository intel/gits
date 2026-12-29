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
#include <memory>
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
// The recorder keeps the bytes of plain memory that commands use, apart from each
// other ("fragments"), as it does not know how the application allocated them. The player
// gives each fragment a buffer of its own, from the first command that uses its bytes or the
// first update of them, whichever comes first in the stream: the update of a fragment that a
// command list uses comes before the command list is executed, after the command that uses
// it. A buffer is kept until the player ends, as the commands of a command list that was not
// executed yet may point into a buffer that later commands replaced.
//
// The player runs the commands of a stream one after another on one thread, so the service
// takes no lock.
class AllocationMapService {
public:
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
  // bytes; null for 0. Plain memory no command or update used before gets a buffer, which
  // needs `size`. Throws for memory the service does not hold and cannot give a buffer to.
  void* Use(uint64_t recorded, size_t size);

  // Where the update of the memory at `recorded` writes the first of `size` bytes. Plain memory
  // the service does not hold gets a buffer. Throws for memory the host cannot write.
  uint8_t* UpdateTarget(uint64_t recorded, size_t size);

  // Whether TranslateStoredAddress and TranslateStoredAddresses change the values they get.
  void SetTranslateStoredAddresses(bool translate);
  bool TranslatesStoredAddresses() const;

  // `value` as an address in the player if it is an address in memory allocated through Level
  // Zero, in a global variable or of a function, else `value`.
  uint64_t TranslateStoredAddress(uint64_t value) const;

  // TranslateStoredAddress of each 8-byte aligned word of the `size` bytes of `data`, which
  // were at `recorded` in the recorded process.
  void TranslateStoredAddresses(uint64_t recorded, uint8_t* data, size_t size) const;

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
  bool Overlaps(uint64_t recorded, size_t size) const;
  uint8_t* AddPlain(uint64_t recorded, size_t size);

  Allocations m_Allocations;
  std::vector<std::unique_ptr<uint8_t[]>> m_PlainBuffers;
  bool m_TranslateStoredAddresses{true};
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

} // namespace gits::levelzero
