// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "launchOverrideLayer.h"

#include <cstring>
#include <iostream>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

// Checks the launch override layer with a driver that only names kernels. It needs no OpenCL
// driver.

namespace gits::opencl {
namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED " << what << std::endl;
  }
}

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

bool Throws(const std::string& text, bool allowNull) {
  try {
    ParseWorkSize(text, allowNull);
  } catch (const std::invalid_argument&) {
    return true;
  }
  return false;
}

void TestParseWorkSize() {
  Check("empty", !ParseWorkSize(" ", true).Set);
  const WorkSizeOverride one = ParseWorkSize("64", false);
  Check("one size", one.Set && !one.Null && one.Sizes == std::vector<uint64_t>{64});
  const WorkSizeOverride list = ParseWorkSize(" 256 , 4 ", false);
  Check("sizes", list.Sizes == std::vector<uint64_t>{256, 4});
  Check("null", ParseWorkSize("null", true).Null);
  Check("a global size cannot be null", Throws("null", false));
  Check("zero", Throws("0", true));
  Check("not a number", Throws("64x2", true));
  Check("an empty dimension", Throws("64,,2", true));
}

ArrayArgument<uint64_t> Size(std::vector<uint64_t> values) {
  ArrayArgument<uint64_t> size;
  size.HasValue = true;
  size.Data = std::move(values);
  return size;
}

void TestApplyWorkSize() {
  ArrayArgument<uint64_t> size = Size({256, 8, 2});
  Check("one size for every dimension", ApplyWorkSize(ParseWorkSize("16", false), 3, size) &&
                                            size.Data == std::vector<uint64_t>{16, 16, 16});
  size = Size({256, 8, 2});
  Check("the dimensions after the sizes keep theirs",
        ApplyWorkSize(ParseWorkSize("128,4", false), 3, size) &&
            size.Data == std::vector<uint64_t>{128, 4, 2});
  size = Size({256});
  Check("sizes after the dimensions are ignored",
        ApplyWorkSize(ParseWorkSize("128,4", false), 1, size) &&
            size.Data == std::vector<uint64_t>{128});
  size = Size({64});
  Check("null", ApplyWorkSize(ParseWorkSize("null", true), 1, size) && !size.HasValue);
  ArrayArgument<uint64_t> none;
  Check("a recorded null with sizes for too few dimensions",
        !ApplyWorkSize(ParseWorkSize("8,8", false), 3, none) && !none.HasValue);
  none = {};
  Check("a recorded null with one size", ApplyWorkSize(ParseWorkSize("8", false), 2, none) &&
                                             none.Data == std::vector<uint64_t>{8, 8});
}

struct Launch {
  explicit Launch(uint32_t dimensions, const size_t* local = nullptr)
      : command(1, nullptr, nullptr, dimensions, nullptr, GLOBAL, local, 0, nullptr) {}
  static constexpr size_t GLOBAL[] = {256, 4, 2};
  clEnqueueNDRangeKernelCommand command;
};

void TestLayer() {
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
  Check("launch 1 is left as it is", !launches[0]->command.m_Skip &&
                                         launches[0]->command.m_global_work_size.Data[0] == 256 &&
                                         launches[0]->command.m_local_work_size.HasValue);
  Check("launch 2 is skipped", launches[1]->command.m_Skip);
  Check("launch 3 has other work sizes",
        !launches[2]->command.m_Skip &&
            launches[2]->command.m_global_work_size.Data == std::vector<uint64_t>{128} &&
            !launches[2]->command.m_local_work_size.HasValue);
  Check("a skipped launch keeps its work sizes",
        launches[3]->command.m_Skip && launches[3]->command.m_global_work_size.Data[0] == 256);
}

void TestWithoutExecution() {
  LaunchOverrideConfig config;
  config.SkipLaunches = "+";
  LaunchOverrideLayer layer(config, PluginDriverFunctions{}, false);
  Launch launch(1);
  layer.Pre(launch.command);
  Check("nothing is skipped without execution", !launch.command.m_Skip);
}

} // namespace
} // namespace gits::opencl

int main() {
  gits::opencl::TestParseWorkSize();
  gits::opencl::TestApplyWorkSize();
  gits::opencl::TestLayer();
  gits::opencl::TestWithoutExecution();
  if (gits::opencl::g_Failures != 0) {
    std::cout << gits::opencl::g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All checks passed" << std::endl;
  return 0;
}
