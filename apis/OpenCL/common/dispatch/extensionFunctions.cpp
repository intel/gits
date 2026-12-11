// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "extensionFunctions.h"

#include "clDispatchAuto.h"
#include "driverRouting.h"

#include <vector>

namespace gits::opencl {

namespace {

// The platforms of the real OpenCL library.
std::vector<cl_platform_id> GetRealPlatforms() {
  const auto getPlatformIDs = g_DispatchTable.clGetPlatformIDs.load(std::memory_order_acquire);
  cl_uint count = 0;
  if (getPlatformIDs(0, nullptr, &count) != CL_SUCCESS || count == 0) {
    return {};
  }
  std::vector<cl_platform_id> platforms(count);
  if (getPlatformIDs(count, platforms.data(), &count) != CL_SUCCESS) {
    return {};
  }
  platforms.resize(count);
  return platforms;
}

// Asks every platform of the real library for its function `name` and binds each one
// returned to the driver of its platform. Returns the number of functions bound.
size_t BindFunctionOfEveryPlatform(const CommandBinding& binding, const char* name) {
  const auto getFunctionForPlatform =
      g_DispatchTable.clGetExtensionFunctionAddressForPlatform.load(std::memory_order_acquire);
  size_t bound = 0;
  for (const cl_platform_id platform : GetRealPlatforms()) {
    void* function = getFunctionForPlatform(platform, name);
    if (function != nullptr) {
      binding.BindDriverFunction(GetDriverId(platform), function);
      ++bound;
    }
  }
  return bound;
}

} // namespace

ExtensionFunctionBinding BindExtensionFunction(const char* name,
                                               void* function,
                                               cl_platform_id platform) {
  const CommandBinding* binding = FindCommandBinding(name);
  if (binding == nullptr) {
    return ExtensionFunctionBinding::NotACommand;
  }
  if (!binding->IsRoutedByDriver()) {
    return binding->BindLibraryFunction(function) ? ExtensionFunctionBinding::Bound
                                                  : ExtensionFunctionBinding::OtherFunctionInUse;
  }
  if (platform != nullptr) {
    binding->BindDriverFunction(GetDriverId(platform), function);
    return ExtensionFunctionBinding::Bound;
  }
  return BindFunctionOfEveryPlatform(*binding, name) > 0 ? ExtensionFunctionBinding::Bound
                                                         : ExtensionFunctionBinding::DriverUnknown;
}

} // namespace gits::opencl
