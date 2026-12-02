// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "orderingRecorder.h"
#include "windowTrackingService.h"

namespace gits {
namespace vulkan {

class CaptureManager;

class WindowCaptureLayer : public Layer {
public:
  WindowCaptureLayer(CaptureManager& manager, stream::OrderingRecorder& recorder)
      : Layer("WindowCapture"),
        m_Manager(manager),
        m_Recorder(recorder),
        m_WindowTrackingService(manager, recorder) {}

#ifdef VK_USE_PLATFORM_WIN32_KHR
  void Pre(vkCreateWin32SurfaceKHRCommand& command) override;
  void Post(vkCreateWin32SurfaceKHRCommand& command) override;
#endif
#ifdef VK_USE_PLATFORM_XLIB_KHR
  void Pre(vkCreateXlibSurfaceKHRCommand& command) override;
  void Post(vkCreateXlibSurfaceKHRCommand& command) override;
#endif
#ifdef VK_USE_PLATFORM_XCB_KHR
  void Pre(vkCreateXcbSurfaceKHRCommand& command) override;
  void Post(vkCreateXcbSurfaceKHRCommand& command) override;
#endif
#ifdef VK_USE_PLATFORM_WAYLAND_KHR
  void Pre(vkCreateWaylandSurfaceKHRCommand& command) override;
  void Post(vkCreateWaylandSurfaceKHRCommand& command) override;
#endif
  void Pre(vkQueuePresentKHRCommand& command) override;
  void Post(vkCreateSwapchainKHRCommand& command) override;
  void Post(vkDestroySwapchainKHRCommand& command) override;
  void Post(vkDestroySurfaceKHRCommand& command) override;

private:
  CaptureManager& m_Manager;
  stream::OrderingRecorder& m_Recorder;
  WindowTrackingService m_WindowTrackingService;
};

} // namespace vulkan
} // namespace gits
