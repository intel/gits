// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "windowCaptureLayer.h"
#include "captureManager.h"
#include "commandSerializersCustom.h"

#include <cstdlib>

namespace gits {
namespace vulkan {

#ifdef VK_USE_PLATFORM_WIN32_KHR

void WindowCaptureLayer::Pre(vkCreateWin32SurfaceKHRCommand& command) {
  if (!command.m_pCreateInfo.Value || !command.m_pSurface.Value) {
    return;
  }
  RECT clientRect{};
  if (!GetClientRect(command.m_pCreateInfo.Value->hwnd, &clientRect)) {
    return;
  }
  int32_t width = clientRect.right - clientRect.left;
  int32_t height = clientRect.bottom - clientRect.top;
  RECT windowRect{};
  if (!GetWindowRect(command.m_pCreateInfo.Value->hwnd, &windowRect)) {
    return;
  }
  int32_t x = windowRect.left + clientRect.left;
  int32_t y = windowRect.top + clientRect.top;
  bool isVisible = IsWindowVisible(command.m_pCreateInfo.Value->hwnd) == TRUE;

  CreateWindowMetaCommand createWindowMetaCommand(command.m_ThreadId);
  createWindowMetaCommand.m_Key = m_Manager.CreateCommandKey();
  createWindowMetaCommand.m_DisplayProtocol.Value = CreateWindowMetaCommand::DisplayProtocol::WIN;
  createWindowMetaCommand.m_X.Value = x;
  createWindowMetaCommand.m_Y.Value = y;
  createWindowMetaCommand.m_Width.Value = width;
  createWindowMetaCommand.m_Height.Value = height;
  createWindowMetaCommand.m_Visible.Value = isVisible;
  createWindowMetaCommand.m_Hwnd.Value =
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->hwnd);
  createWindowMetaCommand.m_Hinstance.Value =
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->hinstance);

  m_Recorder.Record(createWindowMetaCommand.m_Key,
                    new CreateWindowMetaSerializer(createWindowMetaCommand));
}

void WindowCaptureLayer::Post(vkCreateWin32SurfaceKHRCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pCreateInfo.Value ||
      !command.m_pSurface.Value) {
    return;
  }
  HWND hwnd = command.m_pCreateInfo.Value->hwnd;
  RECT clientRect{};
  if (!GetClientRect(hwnd, &clientRect)) {
    return;
  }
  int32_t width = clientRect.right - clientRect.left;
  int32_t height = clientRect.bottom - clientRect.top;
  RECT windowRect{};
  if (!GetWindowRect(hwnd, &windowRect)) {
    return;
  }
  int32_t x = windowRect.left;
  int32_t y = windowRect.top;
  bool visible = IsWindowVisible(hwnd) == TRUE;
  m_WindowTrackingService.StoreSurface(
      *command.m_pSurface.Value, CreateWindowMetaCommand::DisplayProtocol::WIN,
      reinterpret_cast<uint64_t>(hwnd),
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->hinstance), x, y, width, height,
      visible);
}

#endif // VK_USE_PLATFORM_WIN32_KHR

#ifdef VK_USE_PLATFORM_XLIB_KHR

void WindowCaptureLayer::Pre(vkCreateXlibSurfaceKHRCommand& command) {
  if (!command.m_pCreateInfo.Value || !command.m_pCreateInfo.Value ||
      !command.m_pCreateInfo.Value->dpy) {
    return;
  }
  Display* display = command.m_pCreateInfo.Value->dpy;
  Window window = command.m_pCreateInfo.Value->window;

  int32_t x{};
  int32_t y{};
  int32_t width{};
  int32_t height{};
  bool visible{true};

  XWindowAttributes attrs;
  if (XGetWindowAttributes(display, window, &attrs)) {
    x = attrs.x;
    y = attrs.y;
    width = attrs.width;
    height = attrs.height;
    visible = (attrs.map_state == IsViewable);

    Window child{};
    int rootX{};
    int rootY{};
    if (XTranslateCoordinates(display, window, attrs.root, 0, 0, &rootX, &rootY, &child)) {
      x = rootX;
      y = rootY;
    }
  }

  CreateWindowMetaCommand createWindowMetaCommand(command.m_ThreadId);
  createWindowMetaCommand.m_Key = m_Manager.CreateCommandKey();
  createWindowMetaCommand.m_DisplayProtocol.Value = CreateWindowMetaCommand::DisplayProtocol::XLIB;
  createWindowMetaCommand.m_X.Value = x;
  createWindowMetaCommand.m_Y.Value = y;
  createWindowMetaCommand.m_Width.Value = width;
  createWindowMetaCommand.m_Height.Value = height;
  createWindowMetaCommand.m_Visible.Value = visible;
  createWindowMetaCommand.m_Hwnd.Value = reinterpret_cast<uint64_t>(display);
  createWindowMetaCommand.m_Hinstance.Value = reinterpret_cast<uint64_t>(window);

  m_Recorder.Record(createWindowMetaCommand.m_Key,
                    new CreateWindowMetaSerializer(createWindowMetaCommand));
}

void WindowCaptureLayer::Post(vkCreateXlibSurfaceKHRCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pSurface.Value ||
      !command.m_pCreateInfo.Value || !command.m_pCreateInfo.Value->dpy) {
    return;
  }
  Display* display = command.m_pCreateInfo.Value->dpy;
  Window window = command.m_pCreateInfo.Value->window;

  int32_t x{};
  int32_t y{};
  int32_t width{};
  int32_t height{};
  bool visible{true};

  XWindowAttributes attrs;
  if (XGetWindowAttributes(display, window, &attrs)) {
    x = attrs.x;
    y = attrs.y;
    width = attrs.width;
    height = attrs.height;
    visible = (attrs.map_state == IsViewable);

    Window child{};
    int rootX{};
    int rootY{};
    if (XTranslateCoordinates(display, window, attrs.root, 0, 0, &rootX, &rootY, &child)) {
      x = rootX;
      y = rootY;
    }
  }

  m_WindowTrackingService.StoreSurface(
      *command.m_pSurface.Value, CreateWindowMetaCommand::DisplayProtocol::XLIB,
      reinterpret_cast<uint64_t>(display), reinterpret_cast<uint64_t>(window), x, y, width, height,
      visible);
}

#endif // VK_USE_PLATFORM_XLIB_KHR

#ifdef VK_USE_PLATFORM_XCB_KHR

void WindowCaptureLayer::Pre(vkCreateXcbSurfaceKHRCommand& command) {
  if (!command.m_pCreateInfo.Value || !command.m_pCreateInfo.Value ||
      !command.m_pCreateInfo.Value->connection) {
    return;
  }
  xcb_connection_t* connection = command.m_pCreateInfo.Value->connection;
  xcb_window_t window = command.m_pCreateInfo.Value->window;

  int32_t x{};
  int32_t y{};
  int32_t width{};
  int32_t height{};
  bool visible{true};
  xcb_window_t rootWindow{};

  xcb_get_geometry_cookie_t geom_cookie = xcb_get_geometry(connection, window);
  xcb_get_geometry_reply_t* geom = xcb_get_geometry_reply(connection, geom_cookie, nullptr);

  if (geom) {
    x = geom->x;
    y = geom->y;
    width = geom->width;
    height = geom->height;
    rootWindow = geom->root;
    free(geom);
  }

  if (rootWindow != 0) {
    xcb_translate_coordinates_cookie_t translateCookie =
        xcb_translate_coordinates(connection, window, rootWindow, 0, 0);
    xcb_translate_coordinates_reply_t* translated =
        xcb_translate_coordinates_reply(connection, translateCookie, nullptr);
    if (translated) {
      x = translated->dst_x;
      y = translated->dst_y;
      free(translated);
    }
  }

  xcb_get_window_attributes_cookie_t attr_cookie = xcb_get_window_attributes(connection, window);
  xcb_get_window_attributes_reply_t* attr =
      xcb_get_window_attributes_reply(connection, attr_cookie, nullptr);

  if (attr) {
    visible = attr->map_state == XCB_MAP_STATE_VIEWABLE;
    free(attr);
  }

  CreateWindowMetaCommand createWindowMetaCommand(command.m_ThreadId);
  createWindowMetaCommand.m_Key = m_Manager.CreateCommandKey();
  createWindowMetaCommand.m_DisplayProtocol.Value = CreateWindowMetaCommand::DisplayProtocol::XCB;
  createWindowMetaCommand.m_X.Value = x;
  createWindowMetaCommand.m_Y.Value = y;
  createWindowMetaCommand.m_Width.Value = width;
  createWindowMetaCommand.m_Height.Value = height;
  createWindowMetaCommand.m_Visible.Value = visible;
  createWindowMetaCommand.m_Hwnd.Value = reinterpret_cast<uint64_t>(connection);
  createWindowMetaCommand.m_Hinstance.Value = static_cast<uint64_t>(window);

  m_Recorder.Record(createWindowMetaCommand.m_Key,
                    new CreateWindowMetaSerializer(createWindowMetaCommand));
}

void WindowCaptureLayer::Post(vkCreateXcbSurfaceKHRCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pSurface.Value ||
      !command.m_pCreateInfo.Value || !command.m_pCreateInfo.Value->connection) {
    return;
  }
  xcb_connection_t* connection = command.m_pCreateInfo.Value->connection;
  xcb_window_t window = command.m_pCreateInfo.Value->window;

  int32_t x{};
  int32_t y{};
  int32_t width{};
  int32_t height{};
  bool visible{true};
  xcb_window_t rootWindow{};

  xcb_get_geometry_cookie_t geom_cookie = xcb_get_geometry(connection, window);
  xcb_get_geometry_reply_t* geom = xcb_get_geometry_reply(connection, geom_cookie, nullptr);

  if (geom) {
    x = geom->x;
    y = geom->y;
    width = geom->width;
    height = geom->height;
    rootWindow = geom->root;
    free(geom);
  }

  if (rootWindow != 0) {
    xcb_translate_coordinates_cookie_t translateCookie =
        xcb_translate_coordinates(connection, window, rootWindow, 0, 0);
    xcb_translate_coordinates_reply_t* translated =
        xcb_translate_coordinates_reply(connection, translateCookie, nullptr);
    if (translated) {
      x = translated->dst_x;
      y = translated->dst_y;
      free(translated);
    }
  }

  xcb_get_window_attributes_cookie_t attr_cookie = xcb_get_window_attributes(connection, window);
  xcb_get_window_attributes_reply_t* attr =
      xcb_get_window_attributes_reply(connection, attr_cookie, nullptr);

  if (attr) {
    visible = attr->map_state == XCB_MAP_STATE_VIEWABLE;
    free(attr);
  }

  m_WindowTrackingService.StoreSurface(*command.m_pSurface.Value,
                                       CreateWindowMetaCommand::DisplayProtocol::XCB,
                                       reinterpret_cast<uint64_t>(connection),
                                       static_cast<uint64_t>(window), x, y, width, height, visible);
}
#endif // VK_USE_PLATFORM_XCB_KHR

#ifdef VK_USE_PLATFORM_WAYLAND_KHR

void WindowCaptureLayer::Pre(vkCreateWaylandSurfaceKHRCommand& command) {
  if (!command.m_pCreateInfo.Value || !command.m_pCreateInfo.Value->display ||
      !command.m_pCreateInfo.Value->surface || !command.m_pSurface.Value) {
    return;
  }
  CreateWindowMetaCommand createWindowMetaCommand(command.m_ThreadId);
  createWindowMetaCommand.m_Key = m_Manager.CreateCommandKey();
  createWindowMetaCommand.m_DisplayProtocol.Value =
      CreateWindowMetaCommand::DisplayProtocol::WAYLAND;
  createWindowMetaCommand.m_X.Value = 0;
  createWindowMetaCommand.m_Y.Value = 0;
  createWindowMetaCommand.m_Width.Value = 0;
  createWindowMetaCommand.m_Height.Value = 0;
  createWindowMetaCommand.m_Visible.Value = true;
  createWindowMetaCommand.m_Hwnd.Value =
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->display);
  createWindowMetaCommand.m_Hinstance.Value =
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->surface);

  m_Recorder.Record(createWindowMetaCommand.m_Key,
                    new CreateWindowMetaSerializer(createWindowMetaCommand));
}

void WindowCaptureLayer::Post(vkCreateWaylandSurfaceKHRCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pCreateInfo.Value ||
      !command.m_pCreateInfo.Value->display || !command.m_pCreateInfo.Value->surface ||
      !command.m_pSurface.Value) {
    return;
  }
  m_WindowTrackingService.StoreSurface(
      *command.m_pSurface.Value, CreateWindowMetaCommand::DisplayProtocol::WAYLAND,
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->display),
      reinterpret_cast<uint64_t>(command.m_pCreateInfo.Value->surface), 0, 0, 0, 0, true);
}

#endif // VK_USE_PLATFORM_WAYLAND_KHR

void WindowCaptureLayer::Post(vkCreateSwapchainKHRCommand& command) {
  if ((command.m_Return.Value != VK_SUCCESS) || !command.m_pCreateInfo.Value ||
      !command.m_pSwapchain.Value || (*command.m_pSwapchain.Value == VK_NULL_HANDLE)) {
    return;
  }
  m_WindowTrackingService.StoreSwapchain(
      *command.m_pSwapchain.Value, command.m_pCreateInfo.Value->surface, command.m_ThreadId,
      static_cast<int32_t>(command.m_pCreateInfo.Value->imageExtent.width),
      static_cast<int32_t>(command.m_pCreateInfo.Value->imageExtent.height));
}

void WindowCaptureLayer::Post(vkDestroySwapchainKHRCommand& command) {
  m_WindowTrackingService.RemoveSwapchain(command.m_swapchain.Value);
}

void WindowCaptureLayer::Post(vkDestroySurfaceKHRCommand& command) {
  m_WindowTrackingService.RemoveSurface(command.m_surface.Value);
}

void WindowCaptureLayer::Pre(vkQueuePresentKHRCommand& command) {
  const VkPresentInfoKHR* presentInfo = command.m_pPresentInfo.Value;
  if (!presentInfo || (presentInfo->swapchainCount && !presentInfo->pSwapchains)) {
    return;
  }
  m_WindowTrackingService.UpdateWindowsForPresent(command.m_ThreadId, *presentInfo);
}

} // namespace vulkan
} // namespace gits
