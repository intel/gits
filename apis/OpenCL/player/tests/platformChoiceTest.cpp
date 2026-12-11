// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "platformChoice.h"

#include <iostream>
#include <optional>
#include <vector>

// Checks which platform of the replay each platform of a stream is replayed on without
// OpenCL.Player.PlatformOverride. It needs no OpenCL driver.

namespace gits::opencl {
namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

constexpr cl_device_type Cpu = CL_DEVICE_TYPE_CPU;
constexpr cl_device_type Gpu = CL_DEVICE_TYPE_GPU | CL_DEVICE_TYPE_DEFAULT;
constexpr cl_device_type Accelerator = CL_DEVICE_TYPE_ACCELERATOR;

void TestSamePlace() {
  const std::vector<cl_device_type> twoGpus = {Gpu, Gpu};
  Check("a place the replay has is the platform at that place",
        DefaultPlatform(twoGpus, 0) == 0 && DefaultPlatform(twoGpus, 1) == 1);
  const std::vector<cl_device_type> cpuFirst = {Cpu, Accelerator, Gpu | Cpu, Gpu};
  Check("a place the replay has is kept without a GPU device there",
        DefaultPlatform(cpuFirst, 0) == 0 && DefaultPlatform(cpuFirst, 1) == 1 &&
            DefaultPlatform(cpuFirst, 3) == 3);
}

void TestMissingPlace() {
  const std::vector<cl_device_type> twoGpus = {Gpu, Gpu};
  Check("a place the replay lacks is the first platform with a GPU device",
        DefaultPlatform(twoGpus, 2) == 0 && DefaultPlatform(twoGpus, 5) == 0);
  const std::vector<cl_device_type> cpuFirst = {Cpu, Accelerator, Gpu | Cpu, Gpu};
  Check("platforms without a GPU device are passed over for a place the replay lacks",
        DefaultPlatform(cpuFirst, 4) == 2 && DefaultPlatform(cpuFirst, 9) == 2);
  const std::vector<cl_device_type> noGpu = {Cpu, Accelerator, 0};
  Check("without a GPU device, the last platform for a place the replay lacks",
        DefaultPlatform(noGpu, 3) == 2 && DefaultPlatform(noGpu, 10) == 2);
  Check("no platform without platforms", !DefaultPlatform({}, 0).has_value());
}

void TestPlatformWithDevice() {
  const std::vector<cl_device_type> types = {Gpu, Accelerator, Cpu | Gpu};
  Check("the first platform with a device of the type",
        PlatformWithDevice(types, CL_DEVICE_TYPE_CPU) == 2 &&
            PlatformWithDevice(types, CL_DEVICE_TYPE_ACCELERATOR) == 1 &&
            PlatformWithDevice(types, CL_DEVICE_TYPE_GPU) == 0);
  Check("no platform without a device of the type",
        !PlatformWithDevice(types, CL_DEVICE_TYPE_CUSTOM).has_value());
}

} // namespace
} // namespace gits::opencl

int main() {
  gits::opencl::TestSamePlace();
  gits::opencl::TestMissingPlace();
  gits::opencl::TestPlatformWithDevice();
  if (gits::opencl::g_Failures != 0) {
    std::cout << gits::opencl::g_Failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "All checks passed" << std::endl;
  return 0;
}
