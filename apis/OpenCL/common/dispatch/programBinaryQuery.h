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

// The sizes of the binaries the driver that owns `program` has for the devices of the
// program, in the order of CL_PROGRAM_DEVICES; zero for a device without one. False if the
// driver does not answer.
inline bool QueryProgramBinarySizes(cl_program program, std::vector<size_t>& sizes) {
  const auto getProgramInfo = g_DispatchTable.clGetProgramInfo.load(std::memory_order_acquire);
  size_t bytes = 0;
  if (getProgramInfo(program, CL_PROGRAM_BINARY_SIZES, 0, nullptr, &bytes) != CL_SUCCESS) {
    return false;
  }
  sizes.assign(bytes / sizeof(size_t), 0);
  return sizes.empty() ||
         getProgramInfo(program, CL_PROGRAM_BINARY_SIZES, sizes.size() * sizeof(size_t),
                        sizes.data(), nullptr) == CL_SUCCESS;
}

// The devices of `program`, in the order of CL_PROGRAM_DEVICES. False if the driver does not
// answer.
inline bool QueryProgramDevices(cl_program program, std::vector<cl_device_id>& devices) {
  const auto getProgramInfo = g_DispatchTable.clGetProgramInfo.load(std::memory_order_acquire);
  size_t bytes = 0;
  if (getProgramInfo(program, CL_PROGRAM_DEVICES, 0, nullptr, &bytes) != CL_SUCCESS) {
    return false;
  }
  devices.assign(bytes / sizeof(cl_device_id), nullptr);
  return devices.empty() ||
         getProgramInfo(program, CL_PROGRAM_DEVICES, devices.size() * sizeof(cl_device_id),
                        devices.data(), nullptr) == CL_SUCCESS;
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
