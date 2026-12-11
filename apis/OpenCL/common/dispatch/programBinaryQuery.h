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
#include <cstdint>
#include <vector>

namespace gits::opencl {

// The elements of the array the driver that owns `program` has for `name`. False if the driver
// does not answer.
template <typename T>
bool QueryProgramArray(cl_program program, cl_program_info name, std::vector<T>& elements) {
  const auto getProgramInfo = g_DispatchTable.clGetProgramInfo.load(std::memory_order_acquire);
  size_t bytes = 0;
  if (getProgramInfo(program, name, 0, nullptr, &bytes) != CL_SUCCESS) {
    return false;
  }
  elements.assign(bytes / sizeof(T), T{});
  return elements.empty() || getProgramInfo(program, name, elements.size() * sizeof(T),
                                            elements.data(), nullptr) == CL_SUCCESS;
}

// The sizes of the binaries the driver that owns `program` has for the devices of the
// program, in the order of CL_PROGRAM_DEVICES; zero for a device without one. False if the
// driver does not answer.
inline bool QueryProgramBinarySizes(cl_program program, std::vector<size_t>& sizes) {
  return QueryProgramArray(program, CL_PROGRAM_BINARY_SIZES, sizes);
}

// The devices of `program`, in the order of CL_PROGRAM_DEVICES. False if the driver does not
// answer.
inline bool QueryProgramDevices(cl_program program, std::vector<cl_device_id>& devices) {
  return QueryProgramArray(program, CL_PROGRAM_DEVICES, devices);
}

// The binaries themselves, in the same order; empty for a device without one.
inline bool QueryProgramBinaries(cl_program program, std::vector<std::vector<uint8_t>>& binaries) {
  std::vector<size_t> sizes;
  if (!QueryProgramBinarySizes(program, sizes)) {
    return false;
  }
  binaries.assign(sizes.size(), {});
  std::vector<unsigned char*> pointers(sizes.size(), nullptr);
  for (size_t i = 0; i < sizes.size(); ++i) {
    binaries[i].resize(sizes[i]);
    pointers[i] = sizes[i] != 0 ? binaries[i].data() : nullptr;
  }
  return pointers.empty() ||
         g_DispatchTable.clGetProgramInfo.load(std::memory_order_acquire)(
             program, CL_PROGRAM_BINARIES, pointers.size() * sizeof(unsigned char*),
             pointers.data(), nullptr) == CL_SUCCESS;
}

} // namespace gits::opencl
