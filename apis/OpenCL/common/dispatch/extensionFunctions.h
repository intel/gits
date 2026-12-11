// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// The functions an application obtains through clGetExtensionFunctionAddress and
// clGetExtensionFunctionAddressForPlatform: the real OpenCL library exports the core API
// and a few Khronos extensions, and every other function is obtained from a driver this
// way. The recorder and the player both make what a lookup returned the function the
// dispatch table calls for the command, so that the calls made after the lookup reach it.

#pragma once

#include "clTypes.h"

namespace gits::opencl {

// What became of a function the real library returned for a command.
enum class ExtensionFunctionBinding {
  // The name is not that of a command of the dispatch table.
  NotACommand,
  // The dispatch table calls the function for the command; for a command routed by driver,
  // for the objects of the driver the function belongs to.
  Bound,
  // The command takes no object to tell two functions apart by, and already calls a
  // different one.
  OtherFunctionInUse,
  // The library was asked for no platform in particular, and no platform returns a
  // function for the name when asked directly, so the driver of the function is unknown.
  DriverUnknown,
};

// Makes `function`, which the real library returned for the command `name` when asked for
// `platform`, or for no platform in particular if `platform` is null, the function the
// dispatch table calls for the command. Without a platform there is no telling which
// driver `function` belongs to, so every platform is asked for its own function instead.
ExtensionFunctionBinding BindExtensionFunction(const char* name,
                                               void* function,
                                               cl_platform_id platform);

// Logs `message` followed by `name` as a warning, once per distinct text.
void WarnOnce(const char* message, const char* name = "");

} // namespace gits::opencl
