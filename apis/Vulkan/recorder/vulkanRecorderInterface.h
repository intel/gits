// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "dispatchTableAuto.h"

namespace gits {
namespace vulkan {

class IRecorderWrapper {
public:
  virtual ~IRecorderWrapper() = default;
  virtual void LoadGlobalLevelFunctions(PFN_vkGetInstanceProcAddr getProcAddr) = 0;
  virtual void LoadInstanceLevelFunctions(PFN_vkGetInstanceProcAddr getProcAddr,
                                          VkInstance instance) = 0;
  virtual void LoadDeviceLevelFunctions(PFN_vkGetDeviceProcAddr getProcAddr, VkDevice device) = 0;
  virtual void LoadDeviceLevelFunctions(void* dispatchKey, VkDevice device) = 0;
  virtual PFN_vkVoidFunction GetFunctionWrapper(const char* name) = 0;
  // False for a device-level command when neither recording nor a layer needs the calls, so the
  // application may call the driver function directly.
  virtual bool WrapsCommand(const char* name) = 0;
  // Calls the driver through the dispatch table of the device that owns the first parameter,
  // without recording. Null if the command is not device-level.
  virtual PFN_vkVoidFunction GetDeviceDispatchFunction(const char* name) = 0;
  // Called by the GITS Vulkan layer before its first LoadGlobalLevelFunctions call. Without it,
  // the recorder runs in interceptor mode.
  virtual void SetLayerMode() = 0;
};

} // namespace vulkan
} // namespace gits

typedef gits::vulkan::IRecorderWrapper*(STDCALL* FGITSRecorderVulkan2)();

extern "C" {
gits::vulkan::IRecorderWrapper* STDCALL GITSRecorderVulkan2() VISIBLE;
}
