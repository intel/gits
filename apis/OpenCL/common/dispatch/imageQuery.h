// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clDispatchAuto.h"

#include <atomic>
#include <cstddef>

namespace gits::opencl {

// What the recorder and the player ask the driver of an image before they size the host
// memory of a command that reads, writes or maps a region of it.
struct ImageProperties {
  size_t ElementSize{};
  cl_mem_object_type Type{};
};

// Asks the driver that owns `image`, which the dispatch table finds. False if the driver
// does not answer, as for an object that is not an image.
inline bool QueryImageProperties(cl_mem image, ImageProperties& properties) {
  size_t elementSize = 0;
  cl_mem_object_type type = 0;
  if (g_DispatchTable.clGetImageInfo.load(std::memory_order_acquire)(
          image, CL_IMAGE_ELEMENT_SIZE, sizeof(elementSize), &elementSize, nullptr) != CL_SUCCESS ||
      g_DispatchTable.clGetMemObjectInfo.load(std::memory_order_acquire)(
          image, CL_MEM_TYPE, sizeof(type), &type, nullptr) != CL_SUCCESS) {
    return false;
  }
  properties.ElementSize = elementSize;
  properties.Type = type;
  return true;
}

// The number of coordinates of the origin of a region of `image` that a command reads: four
// for a mipmapped 2D image array or 3D image, whose fourth coordinate is the mip level
// (cl_khr_mipmap_image); three otherwise, also if the driver does not answer. An image is
// mipmapped if it has more than one mip level: num_mip_levels 0 and 1 both create an image of
// a single level, of which drivers read no fourth coordinate. The mip level of an image of
// fewer dimensions takes the place of a coordinate it lacks.
inline size_t ImageOriginCount(cl_mem image) {
  cl_mem_object_type type = 0;
  if (g_DispatchTable.clGetMemObjectInfo.load(std::memory_order_acquire)(
          image, CL_MEM_TYPE, sizeof(type), &type, nullptr) != CL_SUCCESS ||
      (type != CL_MEM_OBJECT_IMAGE2D_ARRAY && type != CL_MEM_OBJECT_IMAGE3D)) {
    return 3;
  }
  cl_uint levels = 0;
  return g_DispatchTable.clGetImageInfo.load(std::memory_order_acquire)(
             image, CL_IMAGE_NUM_MIP_LEVELS, sizeof(levels), &levels, nullptr) == CL_SUCCESS &&
                 levels > 1
             ? 4
             : 3;
}

} // namespace gits::opencl
