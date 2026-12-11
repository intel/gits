// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"

#include <cstddef>
#include <limits>
#include <stdexcept>
#include <string>

// How many bytes of host memory an image or a region of an image takes. The recorder needs it
// to copy the memory a command reads before the driver is called, and the player to give a
// command that reads an image the memory to read it to.

namespace gits::opencl {

// The size of a pixel of the format, 0 for a format the table does not have. A format that is
// packed has the size of its packing, whatever its channel order says.
inline size_t ImageElementSize(cl_channel_order order, cl_channel_type type) {
  size_t channelSize = 0;
  switch (type) {
  case CL_UNORM_SHORT_565:
  case CL_UNORM_SHORT_555:
    return order == CL_RGB || order == CL_RGBx ? 2 : 0;
  case CL_UNORM_INT_101010:
    return order == CL_RGB || order == CL_RGBx ? 4 : 0;
  case CL_UNORM_INT_101010_2:
    return order == CL_RGBA ? 4 : 0;
  case CL_UNORM_INT24:
    // 24 bits of depth, and 8 of stencil with it.
    return order == CL_DEPTH_STENCIL ? 4 : 0;
  case CL_SNORM_INT8:
  case CL_UNORM_INT8:
  case CL_SIGNED_INT8:
  case CL_UNSIGNED_INT8:
    channelSize = 1;
    break;
  case CL_SNORM_INT16:
  case CL_UNORM_INT16:
  case CL_SIGNED_INT16:
  case CL_UNSIGNED_INT16:
  case CL_HALF_FLOAT:
    channelSize = 2;
    break;
  case CL_SIGNED_INT32:
  case CL_UNSIGNED_INT32:
  case CL_FLOAT:
    channelSize = 4;
    break;
  default:
    return 0;
  }

  size_t channels = 0;
  switch (order) {
  case CL_R:
  case CL_A:
  case CL_INTENSITY:
  case CL_LUMINANCE:
  case CL_DEPTH:
    channels = 1;
    break;
  case CL_RG:
  case CL_RA:
  case CL_Rx:
    channels = 2;
    break;
  case CL_RGB:
  case CL_RGx:
  case CL_sRGB:
    channels = 3;
    break;
  case CL_RGBA:
  case CL_BGRA:
  case CL_ARGB:
  case CL_ABGR:
  case CL_RGBx:
  case CL_sRGBA:
  case CL_sBGRA:
  case CL_sRGBx:
    channels = 4;
    break;
  case CL_DEPTH_STENCIL:
    // 32 bits of depth and 8 of stencil, in 8 bytes.
    return type == CL_FLOAT ? 8 : 0;
  default:
    return 0;
  }
  return channels * channelSize;
}

// The bytes from the first one of a region of an image in host memory to the end of its last
// pixel. `region` is the width, the number of rows in a slice and the number of slices, every
// one at least 1 for a region that has pixels; `rowPitch` and `slicePitch` are the bytes
// between two rows and between two slices, where zero means no padding. Zero for an empty
// region. Throws if the size does not fit into memory.
inline size_t ImageRegionExtent(size_t elementSize,
                                size_t width,
                                size_t rows,
                                size_t slices,
                                size_t rowPitch,
                                size_t slicePitch) {
  if (elementSize == 0 || width == 0 || rows == 0 || slices == 0) {
    return 0;
  }
  const size_t max = (std::numeric_limits<size_t>::max)();
  const size_t rowBytes = width * elementSize;
  if (width > max / elementSize) {
    throw std::runtime_error("An image region of " + std::to_string(width) +
                             " pixels per row does not fit into memory.");
  }
  if (rowPitch == 0) {
    rowPitch = rowBytes;
  }
  if (slicePitch == 0) {
    slicePitch = rowPitch * rows;
  }
  if ((rows > 1 && rowPitch > (max - rowBytes) / (rows - 1)) ||
      (slices > 1 && slicePitch > (max - rowBytes) / (slices - 1))) {
    throw std::runtime_error("An image region of " + std::to_string(width) + " x " +
                             std::to_string(rows) + " x " + std::to_string(slices) +
                             " pixels does not fit into memory.");
  }
  return (slices - 1) * slicePitch + (rows - 1) * rowPitch + rowBytes;
}

// The bytes of host memory a region of an image of the type takes, for the commands that read,
// write or map a region: the width, rows and slices of `region`, where the second coordinate
// of the region of a 1D image array counts its images, which lie a slice pitch apart.
inline size_t ImageEnqueueExtent(size_t elementSize,
                                 cl_mem_object_type imageType,
                                 const size_t region[3],
                                 size_t rowPitch,
                                 size_t slicePitch) {
  if (imageType == CL_MEM_OBJECT_IMAGE1D_ARRAY) {
    return ImageRegionExtent(elementSize, region[0], 1, region[1], rowPitch, slicePitch);
  }
  return ImageRegionExtent(elementSize, region[0], region[1], region[2], rowPitch, slicePitch);
}

// The bytes of host memory a rectangle of a buffer takes, for the commands that read or write
// one: from the first byte of the memory to the end of the region, which starts at `origin`.
// Zero pitches mean no padding. Throws if the size does not fit into memory.
inline size_t HostRectBytes(const size_t origin[3],
                            const size_t region[3],
                            size_t rowPitch,
                            size_t slicePitch) {
  if (region[0] == 0 || region[1] == 0 || region[2] == 0) {
    return 0;
  }
  if (rowPitch == 0) {
    rowPitch = region[0];
  }
  if (slicePitch == 0) {
    slicePitch = rowPitch * region[1];
  }
  const size_t max = (std::numeric_limits<size_t>::max)();
  if (origin[1] > max / rowPitch || origin[2] > max / slicePitch) {
    throw std::runtime_error("A rectangle of a buffer starts beyond what fits into memory.");
  }
  const size_t start = origin[2] * slicePitch + origin[1] * rowPitch;
  const size_t extent = ImageRegionExtent(1, region[0], region[1], region[2], rowPitch, slicePitch);
  if (origin[0] > max - start || start + origin[0] > max - extent) {
    throw std::runtime_error("A rectangle of a buffer ends beyond what fits into memory.");
  }
  return start + origin[0] + extent;
}

// The bytes of host memory an image of the description takes when it is created with
// CL_MEM_USE_HOST_PTR or CL_MEM_COPY_HOST_PTR. An image made of a buffer has no host memory.
// Throws for a format the table lacks: the size of its pixels is not known.
inline size_t ImageHostMemorySize(const cl_image_format& format, const cl_image_desc& desc) {
  size_t rows = 1;
  size_t slices = 1;
  switch (desc.image_type) {
  case CL_MEM_OBJECT_IMAGE1D:
    break;
  case CL_MEM_OBJECT_IMAGE2D:
    rows = desc.image_height;
    break;
  case CL_MEM_OBJECT_IMAGE3D:
    rows = desc.image_height;
    slices = desc.image_depth;
    break;
  case CL_MEM_OBJECT_IMAGE1D_ARRAY:
    slices = desc.image_array_size;
    break;
  case CL_MEM_OBJECT_IMAGE2D_ARRAY:
    rows = desc.image_height;
    slices = desc.image_array_size;
    break;
  default:
    return 0;
  }
  const size_t elementSize =
      ImageElementSize(format.image_channel_order, format.image_channel_data_type);
  if (elementSize == 0) {
    throw std::runtime_error("The size of a pixel of the image format with the channel order " +
                             std::to_string(format.image_channel_order) + " and the data type " +
                             std::to_string(format.image_channel_data_type) +
                             " is not known, so the memory the application gives the image "
                             "cannot be recorded.");
  }
  return ImageRegionExtent(elementSize, desc.image_width, rows, slices, desc.image_row_pitch,
                           desc.image_slice_pitch);
}

} // namespace gits::opencl
