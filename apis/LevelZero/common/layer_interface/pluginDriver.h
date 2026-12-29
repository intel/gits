// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "zeTypes.h"

#include <cstddef>
#include <cstdint>

namespace gits::levelzero {

// The functions of the Level Zero driver that the recorder or the player gives a plugin,
// because a plugin is a library of its own and has no dispatch table. They bypass the
// wrappers of the recorder, so a call does not reach the layers or the stream. A plugin may
// call them from the layers it implements.
struct PluginDriverFunctions {
  decltype(&::zeKernelGetName) zeKernelGetName{};
  decltype(&::zeMemGetAllocProperties) zeMemGetAllocProperties{};
  decltype(&::zeMemGetAddressRange) zeMemGetAddressRange{};
  decltype(&::zeMemAllocHost) zeMemAllocHost{};
  decltype(&::zeMemFree) zeMemFree{};
  decltype(&::zeEventPoolCreate) zeEventPoolCreate{};
  decltype(&::zeEventPoolDestroy) zeEventPoolDestroy{};
  decltype(&::zeEventCreate) zeEventCreate{};
  decltype(&::zeEventDestroy) zeEventDestroy{};
  decltype(&::zeEventHostReset) zeEventHostReset{};
  decltype(&::zeEventHostSynchronize) zeEventHostSynchronize{};
  decltype(&::zeEventQueryStatus) zeEventQueryStatus{};
  decltype(&::zeCommandListAppendBarrier) zeCommandListAppendBarrier{};
  decltype(&::zeCommandListAppendMemoryCopy) zeCommandListAppendMemoryCopy{};
  decltype(&::zeCommandListAppendImageCopyToMemory) zeCommandListAppendImageCopyToMemory{};
  // A driver without graphs answers ZE_RESULT_ERROR_UNSUPPORTED_FEATURE.
  ze_result_t(ZE_APICALL* zeCommandListIsGraphCaptureEnabledExt)(ze_command_list_handle_t){};
  // Provided by GITS rather than the driver, and only by the player, whose commands hold the
  // addresses of the stream in their pointers and kernel arguments. Returns the address in the
  // player of `recorded`, if it is one in memory the player holds, else `recorded`. `orEnd` tells
  // that it may also be the end of memory, as a kernel argument may; the address of a byte that
  // is read or written is looked up without it, as other memory may start there.
  uint64_t (*ReplayAddress)(uint64_t recorded, bool orEnd){};
  // The reverse, for each 8-byte word of the `size` bytes at `data`, aligned as one at
  // `source` in the player. Returns how many words changed. Adds to `ambiguous` the words
  // that are the start of one allocation and the end of another, which give different
  // addresses of the stream: what they are in the stream is not known.
  size_t (*StreamAddresses)(uint8_t* data, size_t size, uint64_t source, size_t* ambiguous){};
};

} // namespace gits::levelzero
