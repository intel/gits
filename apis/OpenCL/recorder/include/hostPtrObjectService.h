// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <unordered_map>
#include <vector>

namespace gits::opencl {

// The layout of an image in the memory of the host it was created with.
struct HostImageLayout {
  cl_mem_object_type Type{};
  size_t Width{};
  size_t Height{};
  size_t Depth{};
  size_t ArraySize{};
  size_t ElementSize{};
  size_t RowPitch{};
  size_t SlicePitch{};
};

// A write of whole rows, whole slices or a run of pixels of an image.
struct HostImageWrite {
  std::array<size_t, 3> Origin{};
  std::array<size_t, 3> Region{};
  size_t RowPitch{};
  size_t SlicePitch{};
  // The bytes of the memory of the host the write reads.
  uint64_t Offset{};
  size_t Size{};
};

// The write that covers the `size` bytes at `offset` in the memory of an image of `layout`:
// the run of pixels of a 1D image, the rows of a 2D image or of one slice, or else the slices
// or the images of an array. Nothing if the bytes hold no pixel, such as the end of a row
// beyond its last pixel.
std::optional<HostImageWrite> CoveringImageWrite(const HostImageLayout& layout,
                                                 uint64_t offset,
                                                 size_t size);

// Keeps the memory objects created with CL_MEM_USE_HOST_PTR over memory of the host, which the
// application may write without a command, the objects that use their memory (sub-buffers and
// images created from a buffer), and the kernel arguments set to any of them. Objects and
// kernels are known by their keys. Only the objects of contexts with a device that shares memory
// with the host are kept (see hostPtrMemoryCapture.h): the memory of an object whose devices
// all share memory with the host is followed by UsmMemoryService (Followed), that of the
// others is checked once (TakeUnchecked).
class HostPtrObjectService {
public:
  // Constructed by the first call that asks for it and never destroyed: other threads may
  // still use it when the process exits.
  static HostPtrObjectService& Get();

  HostPtrObjectService() = default;
  HostPtrObjectService(const HostPtrObjectService&) = delete;
  HostPtrObjectService& operator=(const HostPtrObjectService&) = delete;

  // The hash of `size` bytes at `data`, by which memory is compared.
  static uint64_t Hash(const void* data, size_t size);

  // Whether an object is kept, which spares the callers any work without one. Takes no lock.
  bool HasObjects() const;

  // `object` was created with CL_MEM_USE_HOST_PTR over the `size` bytes at `address`, whose
  // hash was `hash` then.
  void Created(GITSKey object, uint64_t address, size_t size, uint64_t hash);
  // An object whose memory UsmMemoryService follows: its handle, its memory, the identity of
  // the allocation of the service, and its layout if it is an image.
  struct Followed {
    cl_mem Handle{};
    uint64_t Address{};
    size_t Size{};
    uint64_t Allocation{};
    std::optional<HostImageLayout> Image;
  };
  void Created(GITSKey object, Followed followed);
  // `object` uses the memory of `parent` from `offset` on. No-op if `parent` is not kept.
  void Derived(GITSKey object, GITSKey parent, uint64_t offset);
  // `object` ceased to exist. Returns the memory and the allocation of an object whose memory
  // was followed, which UsmMemoryService is to forget.
  struct Forgotten {
    uint64_t Address{};
    uint64_t Allocation{};
  };
  std::optional<Forgotten> Released(GITSKey object);
  // The device does not see what the host writes to the memory of a followed object, which only
  // a read of the object tells: a driver may copy the memory when it creates the object, as for
  // an image or for memory it cannot use in place. The memory is no longer followed; returns
  // what UsmMemoryService is to forget.
  std::optional<Forgotten> DeviceIgnoresHostWrites(GITSKey object);

  // The memory of the host an object uses: that of the object created with it, `Root`.
  struct Memory {
    GITSKey Root{};
    uint64_t Address{};
    size_t Size{};
    // Where the object asked about starts in the memory.
    uint64_t Offset{};
    // Whether UsmMemoryService follows the memory, and the handle and the layout of the root.
    bool Followed{};
    cl_mem Handle{};
    std::optional<HostImageLayout> Image;
  };
  std::optional<Memory> Find(GITSKey object);

  // The argument `index` of `kernel` was set to `object`, or to a value that is no kept object.
  void SetKernelArg(GITSKey kernel, uint32_t index, GITSKey object);
  void ClearKernelArg(GITSKey kernel, uint32_t index);
  // `clone` is a copy of `kernel` and of its arguments.
  void CloneKernel(GITSKey kernel, GITSKey clone);
  void RemoveKernel(GITSKey kernel);
  // The kept objects the arguments of `kernel` are set to.
  std::vector<GITSKey> KernelObjects(GITSKey kernel);

  // The memory `object` uses and its hash when it was created, the first time a command uses
  // the memory; nothing after that, nor for memory that is followed.
  struct Unchecked {
    uint64_t Address{};
    size_t Size{};
    uint64_t Hash{};
  };
  std::optional<Unchecked> TakeUnchecked(GITSKey object);

private:
  struct Root {
    uint64_t Address{};
    size_t Size{};
    uint64_t Hash{};
    bool Checked{};
    std::optional<Followed> Follow;
  };
  struct Alias {
    GITSKey Root{};
    uint64_t Offset{};
  };

  // Keeps `object` as a root, its own alias at offset 0.
  void AddRoot(GITSKey object, Root root);
  // The object `object` is, or uses the memory of, and its offset in it.
  const Alias* FindLocked(GITSKey object) const;

  std::mutex m_Mutex;
  std::unordered_map<GITSKey, Root> m_Roots;
  // Every kept object, by its key: a root is its own alias at offset 0.
  std::unordered_map<GITSKey, Alias> m_Aliases;
  std::unordered_map<GITSKey, std::map<uint32_t, GITSKey>> m_Kernels;
  // The size of m_Aliases, which HasObjects reads without the lock.
  std::atomic<size_t> m_Count{0};
};

} // namespace gits::opencl
