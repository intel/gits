// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "vulkanRecorder.h"
#include "captureManager.h"
#include "log.h"
#include "configurator.h"

namespace gits {
namespace vulkan {

void RecorderWrapper::LoadGlobalLevelFunctions(PFN_vkGetInstanceProcAddr getProcAddr) {
  // Runs in both modes before the application's first vkCreateInstance is forwarded.
  std::call_once(m_ValidationCheckFlag, [this] { CheckValidationConfig(); });
  CaptureManager::Get().LoadGlobalFunctions(getProcAddr);
}

void RecorderWrapper::LoadInstanceLevelFunctions(PFN_vkGetInstanceProcAddr getProcAddr,
                                                 VkInstance instance) {
  CaptureManager::Get().LoadInstanceFunctions(getProcAddr, instance);
}

void RecorderWrapper::LoadDeviceLevelFunctions(PFN_vkGetDeviceProcAddr getProcAddr,
                                               VkDevice device) {
  CaptureManager::Get().LoadDeviceFunctions(getProcAddr, device);
}

void RecorderWrapper::LoadDeviceLevelFunctions(void* dispatchKey, VkDevice device) {
  CaptureManager::Get().LoadDeviceFunctions(dispatchKey, device);
}

PFN_vkVoidFunction RecorderWrapper::GetFunctionWrapper(const char* name) {
  return CaptureManager::Get().GetFunctionWrapper(name);
}

bool RecorderWrapper::WrapsCommand(const char* name) {
  return CaptureManager::Get().WrapsCommand(name);
}

PFN_vkVoidFunction RecorderWrapper::GetDeviceDispatchFunction(const char* name) {
  return CaptureManager::Get().GetDeviceDispatchFunction(name);
}

void RecorderWrapper::SetLayerMode() {
  m_LayerMode = true;
}

void RecorderWrapper::CheckValidationConfig() {
  LOG_DEBUG << "Vulkan recorder runs in " << (m_LayerMode ? "layer" : "interceptor") << " mode";
  if (!Configurator::Get().common.shared.validation.enabled) {
    return;
  }
  if (m_LayerMode) {
    GITS_ASSERT(false,
                "Common.Shared.Validation.Enabled is set, but the GITS Vulkan layer cannot add "
                "VK_LAYER_KHRONOS_validation to the layer chain. Turn the option off and enable "
                "VK_LAYER_KHRONOS_validation with vkconfig or VK_INSTANCE_LAYERS instead.");
  } else {
    GITS_ASSERT(false, "Common.Shared.Validation.Enabled is set, but validation while recording "
                       "Vulkan is not supported yet. Turn the option off to record.");
  }
}

} // namespace vulkan
} // namespace gits

std::unique_ptr<gits::vulkan::RecorderWrapper> g_RecorderWrapper;

gits::vulkan::IRecorderWrapper* STDCALL GITSRecorderVulkan2() {
  if (!g_RecorderWrapper) {
    try {
      g_RecorderWrapper = std::make_unique<gits::vulkan::RecorderWrapper>();
    } catch (const std::exception& e) {
      LOG_ERROR << "Cannot initialize recorder: " << e.what() << std::endl;
      exit(EXIT_FAILURE);
    }
  }
  gits::Configurator::Instance().LogUnspportedConfigUsage(gits::ApiBool::VK);
  return g_RecorderWrapper.get();
}
