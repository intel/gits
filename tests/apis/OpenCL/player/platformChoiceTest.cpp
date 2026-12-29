// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "platformChoice.h"

#include <catch2/catch_test_macros.hpp>

#include <optional>
#include <vector>

// Checks which platform of the replay each platform of a stream is replayed on without
// OpenCL.Player.PlatformOverride. It needs no OpenCL driver.

namespace gits::opencl {
namespace {

constexpr cl_device_type Cpu = CL_DEVICE_TYPE_CPU;
constexpr cl_device_type Gpu = CL_DEVICE_TYPE_GPU | CL_DEVICE_TYPE_DEFAULT;
constexpr cl_device_type Accelerator = CL_DEVICE_TYPE_ACCELERATOR;

TEST_CASE("OpenCL platform choice: same place", "[OpenCL][platformChoice]") {
  const std::vector<cl_device_type> twoGpus = {Gpu, Gpu};
  UNSCOPED_INFO("a place the replay has is the platform at that place");
  CHECK((DefaultPlatform(twoGpus, 0) == 0 && DefaultPlatform(twoGpus, 1) == 1));
  const std::vector<cl_device_type> cpuFirst = {Cpu, Accelerator, Gpu | Cpu, Gpu};
  UNSCOPED_INFO("a place the replay has is kept without a GPU device there");
  CHECK((DefaultPlatform(cpuFirst, 0) == 0 && DefaultPlatform(cpuFirst, 1) == 1 &&
         DefaultPlatform(cpuFirst, 3) == 3));
}

TEST_CASE("OpenCL platform choice: missing place", "[OpenCL][platformChoice]") {
  const std::vector<cl_device_type> twoGpus = {Gpu, Gpu};
  UNSCOPED_INFO("a place the replay lacks is the first platform with a GPU device");
  CHECK((DefaultPlatform(twoGpus, 2) == 0 && DefaultPlatform(twoGpus, 5) == 0));
  const std::vector<cl_device_type> cpuFirst = {Cpu, Accelerator, Gpu | Cpu, Gpu};
  UNSCOPED_INFO("platforms without a GPU device are passed over for a place the replay lacks");
  CHECK((DefaultPlatform(cpuFirst, 4) == 2 && DefaultPlatform(cpuFirst, 9) == 2));
  const std::vector<cl_device_type> noGpu = {Cpu, Accelerator, 0};
  UNSCOPED_INFO("without a GPU device, the last platform for a place the replay lacks");
  CHECK((DefaultPlatform(noGpu, 3) == 2 && DefaultPlatform(noGpu, 10) == 2));
  UNSCOPED_INFO("no platform without platforms");
  CHECK(!DefaultPlatform({}, 0).has_value());
}

TEST_CASE("OpenCL platform choice: platform with device", "[OpenCL][platformChoice]") {
  const std::vector<cl_device_type> types = {Gpu, Accelerator, Cpu | Gpu};
  UNSCOPED_INFO("the first platform with a device of the type");
  CHECK((PlatformWithDevice(types, CL_DEVICE_TYPE_CPU) == 2 &&
         PlatformWithDevice(types, CL_DEVICE_TYPE_ACCELERATOR) == 1 &&
         PlatformWithDevice(types, CL_DEVICE_TYPE_GPU) == 0));
  UNSCOPED_INFO("no platform without a device of the type");
  CHECK(!PlatformWithDevice(types, CL_DEVICE_TYPE_CUSTOM).has_value());
}

} // namespace
} // namespace gits::opencl
