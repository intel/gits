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
#include <cstdint>

namespace gits::opencl {

// A value among the properties of an object that is not a number.
enum class PropertyValue : uint8_t {
  Device,
  // A Windows handle of memory or of a semaphore, opaque NT or KMT, that another API exported.
  ExportedHandle,
  // A handle of another kind, or the name of a handle, which a stream cannot hold.
  UnsupportedHandle,
};

// The values that are not numbers in a list of the properties of a memory object, which holds
// names and values and ends with the name zero. The devices are the value of
// CL_MEM_DEVICE_ID_INTEL and the elements after CL_MEM_DEVICE_HANDLE_LIST_KHR up to
// CL_MEM_DEVICE_HANDLE_LIST_END_KHR; the handles are the values of the external memory handle
// types. Calls `place(index, kind)` for each, in the order of the list, and returns the number of
// elements of the list, its end included. No more than `count` elements are read: a list an
// application passes has only its end, a list held as a copy also has a size.
template <typename PlaceFn>
size_t VisitMemProperties(const cl_mem_properties* properties,
                          PlaceFn&& place,
                          size_t count = SIZE_MAX) {
  size_t i = 0;
  while (i < count && properties[i] != 0) {
    const cl_mem_properties name = properties[i++];
    if (name == CL_MEM_DEVICE_HANDLE_LIST_KHR) {
      while (i < count && properties[i] != CL_MEM_DEVICE_HANDLE_LIST_END_KHR) {
        place(i++, PropertyValue::Device);
      }
      ++i;
      continue;
    }
    if (i < count) {
      switch (name) {
      case CL_MEM_DEVICE_ID_INTEL:
        place(i, PropertyValue::Device);
        break;
      case CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KHR:
      case CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_KMT_KHR:
        place(i, PropertyValue::ExportedHandle);
        break;
      case CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_WIN32_NAME_KHR:
      case CL_EXTERNAL_MEMORY_HANDLE_OPAQUE_FD_KHR:
      case CL_EXTERNAL_MEMORY_HANDLE_DMA_BUF_KHR:
      case CL_EXTERNAL_MEMORY_HANDLE_ANDROID_HARDWARE_BUFFER_KHR:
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

// The flags of a memory object that clCreateBufferWithPropertiesINTEL or
// clCreateImageWithPropertiesINTEL creates: Intel's driver adds the value of CL_MEM_FLAGS in
// the properties to `flags`. No more than `count` elements of the properties are read, as by
// VisitMemProperties.
inline cl_mem_flags IntelMemFlags(cl_mem_flags flags,
                                  const cl_mem_properties* properties,
                                  size_t count = SIZE_MAX) {
  if (properties == nullptr) {
    return flags;
  }
  size_t i = 0;
  while (i < count && properties[i] != 0) {
    const cl_mem_properties name = properties[i++];
    if (name == CL_MEM_DEVICE_HANDLE_LIST_KHR) {
      while (i < count && properties[i] != CL_MEM_DEVICE_HANDLE_LIST_END_KHR) {
        ++i;
      }
    } else if (name == CL_MEM_FLAGS && i < count) {
      flags |= static_cast<cl_mem_flags>(properties[i]);
    }
    ++i;
  }
  return flags;
}

} // namespace gits::opencl
