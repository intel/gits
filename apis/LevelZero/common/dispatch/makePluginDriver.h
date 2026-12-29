// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "pluginDriver.h"
#include "zeDispatchAuto.h"

#include <atomic>

// A function that calls what the dispatch table holds for `name` when it is called. A member of
// the table that was not called yet holds a thunk, which a copy of the member would keep, and
// which looks the function up on each call.
#define GITS_CALL_THROUGH_TABLE(name)                                                              \
  [](auto... args) { return g_DispatchTable.name.load(std::memory_order_acquire)(args...); }

namespace gits::levelzero {

// The functions a plugin may call, through the dispatch table of this binary. A member of the
// table is always callable: it holds the real function or a thunk that resolves it.
inline PluginDriverFunctions MakePluginDriverFunctions() {
  PluginDriverFunctions functions;
#define GITS_PLUGIN_DRIVER_FUNCTION(name) functions.name = GITS_CALL_THROUGH_TABLE(name)
  GITS_PLUGIN_DRIVER_FUNCTION(zeKernelGetName);
  GITS_PLUGIN_DRIVER_FUNCTION(zeMemGetAllocProperties);
  GITS_PLUGIN_DRIVER_FUNCTION(zeMemGetAddressRange);
  GITS_PLUGIN_DRIVER_FUNCTION(zeMemAllocHost);
  GITS_PLUGIN_DRIVER_FUNCTION(zeMemFree);
  GITS_PLUGIN_DRIVER_FUNCTION(zeEventPoolCreate);
  GITS_PLUGIN_DRIVER_FUNCTION(zeEventPoolDestroy);
  GITS_PLUGIN_DRIVER_FUNCTION(zeEventCreate);
  GITS_PLUGIN_DRIVER_FUNCTION(zeEventDestroy);
  GITS_PLUGIN_DRIVER_FUNCTION(zeEventHostReset);
  GITS_PLUGIN_DRIVER_FUNCTION(zeEventHostSynchronize);
  GITS_PLUGIN_DRIVER_FUNCTION(zeEventQueryStatus);
  GITS_PLUGIN_DRIVER_FUNCTION(zeCommandListAppendBarrier);
  GITS_PLUGIN_DRIVER_FUNCTION(zeCommandListAppendMemoryCopy);
  GITS_PLUGIN_DRIVER_FUNCTION(zeCommandListAppendImageCopyToMemory);
  GITS_PLUGIN_DRIVER_FUNCTION(zeCommandListIsGraphCaptureEnabledExt);
#undef GITS_PLUGIN_DRIVER_FUNCTION
  return functions;
}

} // namespace gits::levelzero
