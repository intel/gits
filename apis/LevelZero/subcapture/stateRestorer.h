// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandSerializer.h"
#include "stateTracker.h"

#include <cstddef>
#include <cstdint>
#include <functional>
#include <set>
#include <tuple>
#include <utility>
#include <vector>

namespace gits::levelzero {

// The calls of the driver the restore makes on the replay.
struct RestoreDriver {
  decltype(&::zeCommandListHostSynchronize) zeCommandListHostSynchronize{};
  decltype(&::zeCommandQueueSynchronize) zeCommandQueueSynchronize{};
  decltype(&::zeEventQueryStatus) zeEventQueryStatus{};
  decltype(&::zeFenceQueryStatus) zeFenceQueryStatus{};
  decltype(&::zeCommandListIsGraphCaptureEnabledExt) zeCommandListIsGraphCaptureEnabledExt{};
  decltype(&::zeModuleGetNativeBinary) zeModuleGetNativeBinary{};
  decltype(&::zeCommandListCreate) zeCommandListCreate{};
  decltype(&::zeCommandListCreateImmediate) zeCommandListCreateImmediate{};
  decltype(&::zeCommandListDestroy) zeCommandListDestroy{};
  decltype(&::zeCommandListAppendMemoryCopy) zeCommandListAppendMemoryCopy{};
  decltype(&::zeMemAllocHost) zeMemAllocHost{};
  decltype(&::zeMemFree) zeMemFree{};
};

// The memory of the replay, by the addresses of the stream.
struct ReplayMemory {
  // The address in the replay of the memory at `recorded`; null for memory not held.
  std::function<void*(uint64_t recorded)> Find;
  // Gives the words of `data`, read at `source` in the replay, that are addresses of the
  // replay the addresses of the stream.
  std::function<void(uint8_t* data, size_t size, uint64_t source, size_t* ambiguous)>
      RecordedAddresses;
  // The host memory the application did not allocate through Level Zero that the replay holds:
  // the address of the stream, where the replay holds it and the size of each range.
  std::function<std::vector<std::tuple<uint64_t, const void*, size_t>>()> PlainMemory;
};

using RestoreOutput = std::function<void(const stream::CommandSerializer&)>;

// A command of the stream, as the stream holds it.
class RecordedSerializer : public stream::CommandSerializer {
public:
  RecordedSerializer(CommandId id, const char* data, uint64_t size);
  unsigned Id() const override {
    return static_cast<unsigned>(m_Id);
  }

private:
  CommandId m_Id;
};

// Whether the native binary of a module, a 64-bit ELF file, holds global variables that kernels
// can write. Throws for a binary it cannot read.
bool HasWritableGlobals(const uint8_t* binary, size_t size);

// Throws, with the reason, for a state the restore cannot reproduce.
void CheckRestorable(const StateTracker& tracker, const RestoreDriver& driver);

// Waits for the work of the immediate command lists and queues of the replay, for up to
// `timeout` nanoseconds each. Throws for work that does not complete.
void SynchronizeReplay(const StateTracker& tracker, const RestoreDriver& driver, uint64_t timeout);

// Writes the commands that bring a player into the state of the replay: the objects and their
// state, the advice for the memory and its contents, what the regular command lists hold and the
// signaled events and fences. The work of the replay has to be complete (SynchronizeReplay).
// Returns the keys of the regular lists it leaves empty, as appending what they hold again would
// use a destroyed object or freed memory.
std::set<GITSKey> RestoreState(const StateTracker& tracker,
                               const RestoreDriver& driver,
                               const ReplayMemory& memory,
                               uint32_t threadId,
                               const RestoreOutput& output);

// Writes a synchronize of each immediate command list and queue, so the player does not end
// with work on the device.
void WriteSynchronizes(const StateTracker& tracker, uint32_t threadId, const RestoreOutput& output);

} // namespace gits::levelzero
