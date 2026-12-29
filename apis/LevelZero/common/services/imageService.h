// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "zeTypes.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <mutex>
#include <unordered_map>

namespace gits::levelzero {

// The count of bytes of host memory an image copy uses that cannot be told: that of an image of
// a format without a fixed count of bytes in a pixel, such as a media format.
constexpr size_t UNKNOWN_IMAGE_BYTES = SIZE_MAX;

// The bytes of host memory a copy between `region` of an image of `desc`, or all of it if
// `region` is null, and host memory uses. In the host memory, rows are `rowPitch` bytes apart
// and slices `slicePitch` bytes apart, each packed tightly if 0. As in OpenCL, the layers of a
// 1D image array are the rows of the region (height), and those of a 2D image array its slices
// (depth); a layer of either is a slice of the host memory.
size_t ImageHostBytes(const ze_image_desc_t& desc,
                      const ze_image_region_t* region,
                      uint32_t rowPitch,
                      uint32_t slicePitch);

// The bytes of host memory a copy of `region` uses, from `Offset` bytes after the address of the
// memory, in rows `pitch` bytes apart and slices `slicePitch` bytes apart
// (zeCommandListAppendMemoryCopyRegion).
struct CopyRegionBytes {
  uint64_t Offset{};
  uint64_t Size{};
};

inline CopyRegionBytes CopyRegionHostBytes(const ze_copy_region_t& region,
                                           uint32_t pitch,
                                           uint32_t slicePitch) {
  const uint64_t offset =
      region.originX + uint64_t{region.originY} * pitch + uint64_t{region.originZ} * slicePitch;
  const uint64_t rows = std::max(region.height, 1u) - 1;
  const uint64_t slices = std::max(region.depth, 1u) - 1;
  const uint64_t size = region.width == 0 ? 0 : region.width + rows * pitch + slices * slicePitch;
  return {offset, size};
}

// The images and image views created, by handle, through which the recorder and the player know
// the bytes of host memory a copy between an image and host memory uses.
class ImageService {
public:
  static ImageService& Get();

  // The recorder passes the object's key so a late destroy cannot erase a new image at the
  // same handle. The player creates and destroys images in stream order.
  void Created(ze_image_handle_t image, const ze_image_desc_t& desc, uint64_t key = 0);
  void Destroyed(ze_image_handle_t image, uint64_t key = 0);
  // ImageHostBytes of `image`; UNKNOWN_IMAGE_BYTES for an image whose creation was not seen.
  size_t HostBytes(ze_image_handle_t image,
                   const ze_image_region_t* region,
                   uint32_t rowPitch,
                   uint32_t slicePitch) const;

private:
  struct Image {
    ze_image_desc_t Desc; // Without the chain of extension structures.
    uint64_t Key;
  };
  mutable std::mutex m_Mutex;
  std::unordered_map<ze_image_handle_t, Image> m_Images;
};

} // namespace gits::levelzero
