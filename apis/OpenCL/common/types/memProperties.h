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

// The places of the devices in a list of the properties of a memory object, which holds names
// and values and ends with the name zero: the value of CL_MEM_DEVICE_ID_INTEL, and the
// elements after CL_MEM_DEVICE_HANDLE_LIST_KHR up to CL_MEM_DEVICE_HANDLE_LIST_END_KHR. Calls
// `device(index)` for each, in the order of the list, and returns the number of elements of
// the list, its end included. No more than `count` elements are read: a list an application
// passes has only its end, a list held as a copy also has a size.
template <typename DeviceFn>
size_t VisitMemPropertiesDevices(const cl_mem_properties* properties,
                                 DeviceFn&& device,
                                 size_t count = SIZE_MAX) {
  size_t i = 0;
  while (i < count && properties[i] != 0) {
    const cl_mem_properties name = properties[i++];
    if (name == CL_MEM_DEVICE_HANDLE_LIST_KHR) {
      while (i < count && properties[i] != CL_MEM_DEVICE_HANDLE_LIST_END_KHR) {
        device(i++);
      }
      ++i;
    } else {
      if (name == CL_MEM_DEVICE_ID_INTEL && i < count) {
        device(i);
      }
      ++i;
    }
  }
  return i < count ? i + 1 : count;
}

// The flags of a memory object that clCreateBufferWithPropertiesINTEL or
// clCreateImageWithPropertiesINTEL creates: Intel's driver adds the value of CL_MEM_FLAGS in
// the properties to `flags`. No more than `count` elements of the properties are read, as by
// VisitMemPropertiesDevices.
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
