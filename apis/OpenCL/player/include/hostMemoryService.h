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
// it, so the memory is kept here, by the key of the object it belongs to: that of the
// non-blocking reads and writes of a command queue until clFinish of the queue succeeded or
// the application released its last reference to the queue, and that of a buffer created
// with CL_MEM_USE_HOST_PTR until the application released its last reference to the buffer
// (see referenceCountService.h).
//
// The application releasing its last reference does not mean that the commands that use the
// memory completed. The memory of a released object is freed at the next point at which the
// application waited for commands: a clFinish, a clWaitForEvents or a blocking command that
// succeeded, or a query that found an event complete. Such a point waits for one queue or for
// some events only; that the commands using the memory are among them is what the application
// relied on when it recorded.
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

  // A clWaitForEvents or a blocking command succeeded, or a query found an event complete;
  // frees the memory of released objects.
  void Waited();

  // Keeps `memory`, which the buffer `buffer` uses, as long as the buffer exists.
  void KeepForBuffer(GITSKey buffer, std::vector<uint8_t> memory);

  // The application released its last reference to the object `key`; keeps the memory kept
  // for it until the next point at which the application waited, and forgets where it was
  // mapped.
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

private:
  std::unordered_map<GITSKey, std::vector<std::vector<uint8_t>>> m_ByQueue;
  std::unordered_map<GITSKey, std::vector<uint8_t>> m_ByBuffer;
  std::map<std::pair<GITSKey, uint64_t>, std::vector<MappedRegion>> m_Mapped;
  std::vector<std::vector<uint8_t>> m_Released;
};

} // namespace gits::opencl
