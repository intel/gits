// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "hostMemoryService.h"

#include "clDispatchAuto.h"
#include "log.h"

#include <algorithm>
#include <iterator>
#include <utility>

namespace gits::opencl {

void CopyToMappedRegion(const MappedRegion& region, const std::vector<uint8_t>& data) {
  auto* const address = static_cast<uint8_t*>(region.Address);
  if (!region.IsImage) {
    std::copy(data.begin(), data.end(), address);
    return;
  }
  if (region.RowBytes == 0) {
    return;
  }
  const size_t recordedRowPitch =
      region.RecordedRowPitch != 0 ? region.RecordedRowPitch : region.RowBytes;
  const size_t recordedSlicePitch =
      region.RecordedSlicePitch != 0 ? region.RecordedSlicePitch : recordedRowPitch * region.Rows;
  const size_t rowPitch = region.RowPitch != 0 ? region.RowPitch : region.RowBytes;
  const size_t slicePitch = region.SlicePitch != 0 ? region.SlicePitch : rowPitch * region.Rows;
  for (size_t slice = 0; slice < region.Slices; ++slice) {
    for (size_t row = 0; row < region.Rows; ++row) {
      const size_t source = slice * recordedSlicePitch + row * recordedRowPitch;
      if (source >= data.size()) {
        return;
      }
      const size_t bytes = std::min(region.RowBytes, data.size() - source);
      std::copy_n(data.data() + source, bytes, address + slice * slicePitch + row * rowPitch);
    }
  }
}

namespace {

void CL_CALLBACK FreeMemory(cl_mem, void* memory) {
  delete static_cast<std::vector<uint8_t>*>(memory);
}

} // namespace

void HostMemoryService::KeepUntilFinished(GITSKey key,
                                          cl_command_queue queue,
                                          std::vector<uint8_t> memory) {
  auto kept = m_ByQueue.find(key);
  if (kept == m_ByQueue.end()) {
    if (g_DispatchTable.clRetainCommandQueue.load(std::memory_order_acquire)(queue) != CL_SUCCESS) {
      m_KeptUntilExit.push_back(std::move(memory));
      return;
    }
    kept = m_ByQueue.emplace(key, QueueMemory{queue}).first;
  }
  kept->second.Kept.push_back(std::move(memory));
}

void HostMemoryService::FinishCalled(GITSKey queue, cl_event marker) {
  const auto kept = m_ByQueue.find(queue);
  if (kept == m_ByQueue.end()) {
    return;
  }
  const bool retained =
      g_DispatchTable.clRetainEvent.load(std::memory_order_acquire)(marker) == CL_SUCCESS;
  KeepUntilMarked(kept, retained ? marker : nullptr);
}

void HostMemoryService::Waited() {
  FreeCompleted();
}

void HostMemoryService::KeepForMemObject(cl_mem memObject, std::vector<uint8_t> memory) {
  auto* kept = new std::vector<uint8_t>(std::move(memory));
  if (g_DispatchTable.clSetMemObjectDestructorCallback.load(std::memory_order_acquire)(
          memObject, &FreeMemory, kept) != CL_SUCCESS) {
    m_KeptUntilExit.push_back(std::move(*kept));
    delete kept;
  }
}

void HostMemoryService::Released(GITSKey key) {
  if (const auto kept = m_ByQueue.find(key); kept != m_ByQueue.end()) {
    // A marker without a wait list completes after the commands enqueued before it.
    cl_event marker = nullptr;
    if (g_DispatchTable.clEnqueueMarkerWithWaitList.load(std::memory_order_acquire)(
            kept->second.Queue, 0, nullptr, &marker) != CL_SUCCESS) {
      marker = nullptr;
    }
    KeepUntilMarked(kept, marker);
  }
  m_Mapped.erase(m_Mapped.lower_bound({key, 0}), m_Mapped.upper_bound({key, UINT64_MAX}));
}

void HostMemoryService::KeepUntilMarked(std::unordered_map<GITSKey, QueueMemory>::iterator kept,
                                        cl_event marker) {
  if (marker != nullptr) {
    m_Marked.push_back({marker, std::move(kept->second.Kept)});
  } else {
    std::move(kept->second.Kept.begin(), kept->second.Kept.end(),
              std::back_inserter(m_KeptUntilExit));
  }
  g_DispatchTable.clReleaseCommandQueue.load(std::memory_order_acquire)(kept->second.Queue);
  m_ByQueue.erase(kept);
}

void HostMemoryService::FreeCompleted() {
  const auto getEventInfo = g_DispatchTable.clGetEventInfo.load(std::memory_order_acquire);
  const auto ended = [&](MarkedMemory& marked) {
    cl_int status = CL_QUEUED;
    if (getEventInfo(marked.Marker, CL_EVENT_COMMAND_EXECUTION_STATUS, sizeof(status), &status,
                     nullptr) != CL_SUCCESS ||
        status > CL_COMPLETE) {
      return false;
    }
    // A query of the status is not a host synchronization point, so a wait comes before the free.
    cl_int error = status;
    if (status == CL_COMPLETE) {
      error = g_DispatchTable.clWaitForEvents.load(std::memory_order_acquire)(1, &marked.Marker);
    }
    if (error != CL_SUCCESS) {
      // A marker that failed, as one does after a command it waits for failed, tells nothing of
      // the other commands before it: on an out-of-order queue they may still use the memory.
      if (!m_WarnedOfFailedMarker) {
        m_WarnedOfFailedMarker = true;
        LOG_WARNING << "The player cannot tell that the commands of a queue of the replay "
                       "completed, as "
                    << (status == CL_COMPLETE ? "the wait for the marker after them"
                                              : "the marker after them")
                    << " failed (error " << error
                    << "), so the memory of their reads and writes is kept until the player "
                       "exits.";
      }
      std::move(marked.Kept.begin(), marked.Kept.end(), std::back_inserter(m_KeptUntilExit));
    }
    g_DispatchTable.clReleaseEvent.load(std::memory_order_acquire)(marked.Marker);
    return true;
  };
  m_Marked.erase(std::remove_if(m_Marked.begin(), m_Marked.end(), ended), m_Marked.end());
}

size_t HostMemoryService::BytesKeptUntilExit() const {
  size_t bytes = 0;
  for (const auto& memory : m_KeptUntilExit) {
    bytes += memory.size();
  }
  return bytes;
}

void HostMemoryService::Mapped(GITSKey memObject, uint64_t recorded, const MappedRegion& region) {
  m_Mapped[{memObject, recorded}].push_back(region);
}

const MappedRegion* HostMemoryService::FindMapped(GITSKey memObject, uint64_t recorded) const {
  const auto found = m_Mapped.find({memObject, recorded});
  return found == m_Mapped.end() ? nullptr : &found->second.back();
}

void HostMemoryService::Unmapped(GITSKey memObject, uint64_t recorded) {
  const auto found = m_Mapped.find({memObject, recorded});
  if (found == m_Mapped.end()) {
    return;
  }
  found->second.pop_back();
  if (found->second.empty()) {
    m_Mapped.erase(found);
  }
}

} // namespace gits::opencl
