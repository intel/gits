// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"

namespace gits::opencl {

// The platform and the device of the replay that OpenCL.Player.PlatformOverride and
// OpenCL.Player.DeviceOverride select, for a player that executes commands. Each function
// logs what it selected the first time, and throws, listing what the replay has, if there is
// no such platform or device: the commands of the stream would run elsewhere than chosen.

// The platform at PlatformOverride.Index among those whose vendor contains
// PlatformOverride.Vendor, in any case, or among all if Vendor is empty.
cl_platform_id SelectPlatform();

// The device at DeviceOverride.Index among all devices of `platform`.
cl_device_id SelectDevice(cl_platform_id platform);

} // namespace gits::opencl
