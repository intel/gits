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

} // namespace gits::opencl
