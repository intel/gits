// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "launchOverrideLayer.h"

#include <catch2/catch_test_macros.hpp>

#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

// Checks the launch override layer with a driver that only names kernels. It needs no OpenCL
// driver.

namespace gits::opencl {
namespace {

cl_int CL_API_CALL
FakeGetKernelInfo(cl_kernel, cl_kernel_info name, size_t size, void* value, size_t* sizeRet) {
  const char text[] = "scale";
  if (name != CL_KERNEL_FUNCTION_NAME) {
    return CL_INVALID_VALUE;
  }
  if (sizeRet) {
    *sizeRet = sizeof(text);
  }
  if (value) {
    if (size < sizeof(text)) {
      return CL_INVALID_VALUE;
    }
    std::memcpy(value, text, sizeof(text));
  }
  return CL_SUCCESS;
}

PluginDriverFunctions FakeDriver() {
  PluginDriverFunctions driver;
  driver.clGetKernelInfo = &FakeGetKernelInfo;
  return driver;
}

TEST_CASE("OpenCL launch override parses work sizes", "[OpenCL][launchOverride]") {
  UNSCOPED_INFO("empty");
  CHECK(!ParseWorkSize(" ", true).Set);
  const WorkSizeOverride one = ParseWorkSize("64", false);
  UNSCOPED_INFO("one size");
  CHECK((one.Set && !one.Null && one.Sizes == std::vector<uint64_t>{64}));
  const WorkSizeOverride list = ParseWorkSize(" 256 , 4 ", false);
  UNSCOPED_INFO("sizes");
  CHECK(list.Sizes == std::vector<uint64_t>{256, 4});
  UNSCOPED_INFO("null");
  CHECK(ParseWorkSize("null", true).Null);
  UNSCOPED_INFO("a global size cannot be null");
  CHECK_THROWS_AS(ParseWorkSize("null", false), std::invalid_argument);
  UNSCOPED_INFO("zero");
  CHECK_THROWS_AS(ParseWorkSize("0", true), std::invalid_argument);
  UNSCOPED_INFO("not a number");
  CHECK_THROWS_AS(ParseWorkSize("64x2", true), std::invalid_argument);
  UNSCOPED_INFO("an empty dimension");
  CHECK_THROWS_AS(ParseWorkSize("64,,2", true), std::invalid_argument);
}

ArrayArgument<uint64_t> Size(std::vector<uint64_t> values) {
  ArrayArgument<uint64_t> size;
  size.HasValue = true;
  size.Data = std::move(values);
  return size;
}

TEST_CASE("OpenCL launch override applies work sizes", "[OpenCL][launchOverride]") {
  ArrayArgument<uint64_t> size = Size({256, 8, 2});
  UNSCOPED_INFO("one size for every dimension");
  CHECK((ApplyWorkSize(ParseWorkSize("16", false), 3, size) &&
         size.Data == std::vector<uint64_t>{16, 16, 16}));
  size = Size({256, 8, 2});
  UNSCOPED_INFO("the dimensions after the sizes keep theirs");
  CHECK((ApplyWorkSize(ParseWorkSize("128,4", false), 3, size) &&
         size.Data == std::vector<uint64_t>{128, 4, 2}));
  size = Size({256});
  UNSCOPED_INFO("sizes after the dimensions are ignored");
  CHECK((ApplyWorkSize(ParseWorkSize("128,4", false), 1, size) &&
         size.Data == std::vector<uint64_t>{128}));
  size = Size({64});
  UNSCOPED_INFO("null");
  CHECK((ApplyWorkSize(ParseWorkSize("null", true), 1, size) && !size.HasValue));
  ArrayArgument<uint64_t> none;
  UNSCOPED_INFO("a recorded null with sizes for too few dimensions");
  CHECK((!ApplyWorkSize(ParseWorkSize("8,8", false), 3, none) && !none.HasValue));
  none = {};
  UNSCOPED_INFO("a recorded null with one size");
  CHECK((ApplyWorkSize(ParseWorkSize("8", false), 2, none) &&
         none.Data == std::vector<uint64_t>{8, 8}));
}

struct Launch {
  explicit Launch(uint32_t dimensions, const size_t* local = nullptr)
      : command(1, nullptr, nullptr, dimensions, nullptr, GLOBAL, local, 0, nullptr) {}
  static constexpr size_t GLOBAL[] = {256, 4, 2};
  clEnqueueNDRangeKernelCommand command;
};

TEST_CASE("OpenCL launch override modifies only selected launches", "[OpenCL][launchOverride]") {
  LaunchOverrideConfig config;
  config.SkipLaunches = "2,4";
  config.WorkSizeLaunches = "3-4";
  config.GlobalWorkSize = "128";
  config.LocalWorkSize = "null";
  LaunchOverrideLayer layer(config, FakeDriver(), true);
  const size_t local[] = {64};
  std::vector<std::unique_ptr<Launch>> launches;
  for (int i = 0; i < 4; ++i) {
    launches.push_back(std::make_unique<Launch>(1, local));
    layer.Pre(launches.back()->command);
    if (i == 0) {
      // clEnqueueTask is not numbered: the layer does not handle it.
      clEnqueueTaskCommand task(1, nullptr, nullptr, 0, nullptr);
      static_cast<Layer&>(layer).Pre(task);
    }
  }
  UNSCOPED_INFO("launch 1 is left as it is");
  CHECK((!launches[0]->command.m_Skip && launches[0]->command.m_global_work_size.Data[0] == 256 &&
         launches[0]->command.m_local_work_size.HasValue));
  UNSCOPED_INFO("launch 2 is skipped");
  CHECK(launches[1]->command.m_Skip);
  UNSCOPED_INFO("launch 3 has other work sizes");
  CHECK((!launches[2]->command.m_Skip &&
         launches[2]->command.m_global_work_size.Data == std::vector<uint64_t>{128} &&
         !launches[2]->command.m_local_work_size.HasValue));
  UNSCOPED_INFO("a skipped launch keeps its work sizes");
  CHECK((launches[3]->command.m_Skip && launches[3]->command.m_global_work_size.Data[0] == 256));
}

TEST_CASE("OpenCL launch override does not skip launches without execution",
          "[OpenCL][launchOverride]") {
  LaunchOverrideConfig config;
  config.SkipLaunches = "+";
  LaunchOverrideLayer layer(config, PluginDriverFunctions{}, false);
  Launch launch(1);
  layer.Pre(launch.command);
  UNSCOPED_INFO("nothing is skipped without execution");
  CHECK(!launch.command.m_Skip);
}

} // namespace
} // namespace gits::opencl
