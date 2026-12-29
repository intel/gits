// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "imageService.h"

#include <algorithm>

namespace gits::levelzero {

namespace {

// 0 for a layout without a fixed count of bytes in a pixel.
uint64_t BytesPerPixel(ze_image_format_layout_t layout) {
  switch (layout) {
  case ZE_IMAGE_FORMAT_LAYOUT_8:
    return 1;
  case ZE_IMAGE_FORMAT_LAYOUT_16:
  case ZE_IMAGE_FORMAT_LAYOUT_8_8:
  case ZE_IMAGE_FORMAT_LAYOUT_5_6_5:
  case ZE_IMAGE_FORMAT_LAYOUT_5_5_5_1:
  case ZE_IMAGE_FORMAT_LAYOUT_4_4_4_4:
    return 2;
  case ZE_IMAGE_FORMAT_LAYOUT_8_8_8:
    return 3;
  case ZE_IMAGE_FORMAT_LAYOUT_32:
  case ZE_IMAGE_FORMAT_LAYOUT_8_8_8_8:
  case ZE_IMAGE_FORMAT_LAYOUT_16_16:
  case ZE_IMAGE_FORMAT_LAYOUT_10_10_10_2:
  case ZE_IMAGE_FORMAT_LAYOUT_11_11_10:
    return 4;
  case ZE_IMAGE_FORMAT_LAYOUT_16_16_16:
    return 6;
  case ZE_IMAGE_FORMAT_LAYOUT_16_16_16_16:
  case ZE_IMAGE_FORMAT_LAYOUT_32_32:
    return 8;
  case ZE_IMAGE_FORMAT_LAYOUT_32_32_32:
    return 12;
  case ZE_IMAGE_FORMAT_LAYOUT_32_32_32_32:
    return 16;
  default:
    return 0;
  }
}

} // namespace

size_t ImageHostBytes(const ze_image_desc_t& desc,
                      const ze_image_region_t* region,
                      uint32_t rowPitch,
                      uint32_t slicePitch) {
  const uint64_t bytesPerPixel = BytesPerPixel(desc.format.layout);
  if (bytesPerPixel == 0) {
    return UNKNOWN_IMAGE_BYTES;
  }
  uint64_t width = desc.width;
  uint64_t height = std::max(desc.height, 1u);
  uint64_t depth = std::max(desc.depth, 1u);
  if (region != nullptr) {
    width = region->width;
    height = std::max(region->height, 1u);
    depth = std::max(region->depth, 1u);
  } else if (desc.type == ZE_IMAGE_TYPE_1D || desc.type == ZE_IMAGE_TYPE_BUFFER) {
    height = 1;
    depth = 1;
  } else if (desc.type == ZE_IMAGE_TYPE_1DARRAY) {
    height = std::max(desc.arraylevels, 1u);
    depth = 1;
  } else if (desc.type == ZE_IMAGE_TYPE_2D) {
    depth = 1;
  } else if (desc.type == ZE_IMAGE_TYPE_2DARRAY) {
    depth = std::max(desc.arraylevels, 1u);
  }
  if (width == 0) {
    return 0;
  }
  uint64_t rows = height;
  uint64_t slices = depth;
  if (desc.type == ZE_IMAGE_TYPE_1DARRAY) {
    slices = rows;
    rows = 1;
  }
  const uint64_t row = width * bytesPerPixel;
  const uint64_t rowStride = rowPitch != 0 ? rowPitch : row;
  const uint64_t sliceStride = slicePitch != 0 ? slicePitch : rowStride * rows;
  return static_cast<size_t>((slices - 1) * sliceStride + (rows - 1) * rowStride + row);
}

ImageService& ImageService::Get() {
  static ImageService service;
  return service;
}

void ImageService::Created(ze_image_handle_t image, const ze_image_desc_t& desc, uint64_t key) {
  ze_image_desc_t kept = desc;
  kept.pNext = nullptr;
  const std::lock_guard lock(m_Mutex);
  m_Images[image] = {kept, key};
}

void ImageService::Destroyed(ze_image_handle_t image, uint64_t key) {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Images.find(image);
  if (it != m_Images.end() && it->second.Key == key) {
    m_Images.erase(it);
  }
}

size_t ImageService::HostBytes(ze_image_handle_t image,
                               const ze_image_region_t* region,
                               uint32_t rowPitch,
                               uint32_t slicePitch) const {
  const std::lock_guard lock(m_Mutex);
  const auto it = m_Images.find(image);
  if (it == m_Images.end()) {
    return UNKNOWN_IMAGE_BYTES;
  }
  return ImageHostBytes(it->second.Desc, region, rowPitch, slicePitch);
}

} // namespace gits::levelzero
