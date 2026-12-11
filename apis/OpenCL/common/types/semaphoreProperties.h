// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"
#include "memProperties.h"

#include <cstddef>
#include <cstdint>

namespace gits::opencl {

// The values that are not numbers in a list of the properties of a semaphore, as
// VisitMemProperties visits those of a memory object. The devices are the elements after
// CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR up to CL_SEMAPHORE_DEVICE_HANDLE_LIST_END_KHR; the handles
// are the values of the external semaphore handle types the semaphore imports. The handle types
// after CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR, up to CL_SEMAPHORE_EXPORT_HANDLE_TYPES_LIST_END_KHR,
// are numbers.
template <typename PlaceFn>
size_t VisitSemaphoreProperties(const cl_semaphore_properties_khr* properties,
                                PlaceFn&& place,
                                size_t count = SIZE_MAX) {
  size_t i = 0;
  while (i < count && properties[i] != 0) {
    const cl_semaphore_properties_khr name = properties[i++];
    if (name == CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR ||
        name == CL_SEMAPHORE_EXPORT_HANDLE_TYPES_KHR) {
      while (i < count && properties[i] != 0) {
        if (name == CL_SEMAPHORE_DEVICE_HANDLE_LIST_KHR) {
          place(i, PropertyValue::Device);
        }
        ++i;
      }
      ++i;
      continue;
    }
    if (i < count) {
      switch (name) {
      case CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KHR:
      case CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_KMT_KHR:
        place(i, PropertyValue::ExportedHandle);
        break;
      case CL_SEMAPHORE_HANDLE_OPAQUE_WIN32_NAME_KHR:
      case CL_SEMAPHORE_HANDLE_OPAQUE_FD_KHR:
      case CL_SEMAPHORE_HANDLE_SYNC_FD_KHR:
      case CL_SEMAPHORE_HANDLE_D3D12_FENCE_KHR:
        place(i, PropertyValue::UnsupportedHandle);
        break;
      default:
        break;
      }
    }
    ++i;
  }
  return i < count ? i + 1 : count;
}

} // namespace gits::opencl
