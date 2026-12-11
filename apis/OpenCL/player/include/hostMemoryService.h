// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <cstdint>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gits::opencl {

// Host memory of the player that the driver reads or writes after the command it was given
// to returned. A runner, and the command it holds, is destroyed once the stream reader ran
// it, so the memory is kept here, by the key of the object it belongs to: that of the
// non-blocking reads and writes of a command queue until clFinish of the queue succeeded or
// the application released its last reference to the queue, and that of a buffer created
// with CL_MEM_USE_HOST_PTR until the application released its last reference to the buffer
// (see referenceCountService.h).
//
// The application releasing its last reference does not mean that the commands that use the
// memory completed. The memory of a released object is freed at the next point at which the
// application waited for commands: a clFinish, a clWaitForEvents or a blocking command that
// succeeded. Such a point waits for one queue or for some events only; that the commands
// using the memory are among them is what the application relied on when it recorded.
//
// The runners run on one thread.
class HostMemoryService {
public:
  // Keeps `memory` until the commands enqueued to the queue `queue` completed. Moving a
  // vector keeps the address of its elements.
  void KeepUntilFinished(GITSKey queue, std::vector<uint8_t> memory);

  // clFinish of the queue `queue` succeeded; frees the memory kept for its commands and that
  // of released objects.
  void Finished(GITSKey queue);

  // A clWaitForEvents or a blocking command succeeded; frees the memory of released objects.
  void Waited();

  // Keeps `memory`, which the buffer `buffer` uses, as long as the buffer exists.
  void KeepForBuffer(GITSKey buffer, std::vector<uint8_t> memory);

  // The application released its last reference to the object `key`; keeps the memory kept
  // for it until the next point at which the application waited, and forgets where it was
  // mapped.
  void Released(GITSKey key);

  // The driver mapped a region of the buffer `buffer` at `address`, where the map of the
  // stream returned `recorded`. A driver may map several regions of a buffer at one
  // address; the unmap of that address unmaps the most recent of them.
  void Mapped(GITSKey buffer, uint64_t recorded, void* address);

  // Where the region of `buffer` the map of the stream returned `recorded` for is mapped, or
  // null if it is not.
  void* FindMapped(GITSKey buffer, uint64_t recorded) const;

  // The region of `buffer` at `recorded` was unmapped.
  void Unmapped(GITSKey buffer, uint64_t recorded);

private:
  std::unordered_map<GITSKey, std::vector<std::vector<uint8_t>>> m_ByQueue;
  std::unordered_map<GITSKey, std::vector<uint8_t>> m_ByBuffer;
  std::map<std::pair<GITSKey, uint64_t>, std::vector<void*>> m_Mapped;
  std::vector<std::vector<uint8_t>> m_Released;
};

} // namespace gits::opencl
