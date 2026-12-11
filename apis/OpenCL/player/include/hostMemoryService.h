// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <cstddef>
#include <cstdint>
#include <map>
#include <unordered_map>
#include <utility>
#include <vector>

namespace gits::opencl {

// A region the driver of the replay mapped. The rows and slices of a region of an image lie
// as far apart as the pitches tell, which the driver that recorded and the driver of the
// replay each chose; the stream holds the region as the first one laid it out. A region of a
// buffer has no rows, and one of an image whose pixels the driver did not describe none that
// can be copied.
struct MappedRegion {
  void* Address{};
  bool IsImage{};
  size_t RowBytes{};
  size_t Rows{};
  size_t Slices{};
  size_t RecordedRowPitch{};
  size_t RecordedSlicePitch{};
  size_t RowPitch{};
  size_t SlicePitch{};
};

// The key under which the regions of shared virtual memory the replay mapped are kept: no
// memory object holds them, and no object has the key 0.
inline constexpr GITSKey SVM_REGIONS = 0;

// Copies `data`, what the stream holds of a region, to the region the replay mapped. The
// rows of an image are copied one by one, and nothing is written beyond the last row of the
// mapped region or read beyond the end of `data`.
void CopyToMappedRegion(const MappedRegion& region, const std::vector<uint8_t>& data);

// Host memory of the player that the driver reads or writes after the command it was given
// to returned. A runner, and the command it holds, is destroyed once the stream reader ran
// it, so the memory is kept here until the driver is done with it: that of the non-blocking
// reads and writes of a command queue until the commands enqueued to it before a clFinish of
// the queue or, once the application released its last reference to the queue (see
// referenceCountService.h), before that release completed; that of a memory object created
// with CL_MEM_USE_HOST_PTR until the driver deletes the object, after the commands that use
// it.
//
// So that the commands of a queue can be waited for, the service holds a reference to a
// queue it keeps memory for, and a marker enqueued to it at the call of a clFinish (see
// clFinishRunner) or at the last release by the application. Whether a marker completed is
// asked at the points at which the application waited for commands: a clFinish, a
// clWaitForEvents or a blocking command that succeeded, or a query that found an event
// complete. Only a marker that completed frees the memory: one that failed may have ended while
// other commands still use it, so that memory is kept until the player exits.
//
// The runners run on one thread.
class HostMemoryService {
public:
  HostMemoryService() = default;
  HostMemoryService(const HostMemoryService&) = delete;
  HostMemoryService& operator=(const HostMemoryService&) = delete;

  // Keeps `memory` until the commands enqueued to `queue`, whose key is `key`, completed.
  // Moving a vector keeps the address of its elements.
  void KeepUntilFinished(GITSKey key, cl_command_queue queue, std::vector<uint8_t> memory);

  // clFinish of the queue `queue` was called, and `marker`, which the player enqueued to it
  // then, completes after the commands of the queue so far; frees the memory kept for those
  // commands once the marker completed.
  void FinishCalled(GITSKey queue, cl_event marker);

  // A clFinish, a clWaitForEvents or a blocking command succeeded, or a query found an event
  // complete; frees the memory of the queues whose marker completed.
  void Waited();

  // Keeps `memory`, which `memObject` uses, until the driver deletes the object
  // (clSetMemObjectDestructorCallback); until the player exits if the driver refuses that.
  void KeepForMemObject(cl_mem memObject, std::vector<uint8_t> memory);

  // The application released its last reference to the object `key`: forgets where it was
  // mapped and, for a queue, enqueues the marker after which its memory is freed.
  void Released(GITSKey key);

  // The driver mapped a region of the memory object `memObject` at `address`, where the map
  // of the stream returned `recorded`. A driver may map several regions of an object at one
  // address; the unmap of that address unmaps the most recent of them.
  void Mapped(GITSKey memObject, uint64_t recorded, const MappedRegion& region);

  // The region of `memObject` the map of the stream returned `recorded` for, or null if it is
  // not mapped.
  const MappedRegion* FindMapped(GITSKey memObject, uint64_t recorded) const;

  // The region of `memObject` at `recorded` was unmapped.
  void Unmapped(GITSKey memObject, uint64_t recorded);

  // The bytes kept until the player exits.
  size_t BytesKeptUntilExit() const;

private:
  // Frees the memory whose marker completed.
  void FreeCompleted();

  using Memory = std::vector<std::vector<uint8_t>>;
  struct QueueMemory {
    cl_command_queue Queue{}; // The reference the service holds.
    Memory Kept;
  };

  // Keeps the memory of `kept` until `marker`, which the service holds a reference to,
  // completed; until the player exits if `marker` is null. Releases the queue.
  void KeepUntilMarked(std::unordered_map<GITSKey, QueueMemory>::iterator kept, cl_event marker);

  // The memory of commands of a queue, which `Marker` completes after.
  struct MarkedMemory {
    cl_event Marker{};
    Memory Kept;
  };
  std::unordered_map<GITSKey, QueueMemory> m_ByQueue;
  std::vector<MarkedMemory> m_Marked;
  Memory m_KeptUntilExit;
  bool m_WarnedOfFailedMarker{false};
  std::map<std::pair<GITSKey, uint64_t>, std::vector<MappedRegion>> m_Mapped;
};

} // namespace gits::opencl
