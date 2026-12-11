// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"

#include <cstddef>
#include <cstdint>

namespace gits::opencl {

// The value of the first property `name` in a list of context properties, or 0 if the list is
// null or has no such property. The list is read as by PlatformOfContextProperties.
inline cl_context_properties ContextPropertyValue(const cl_context_properties* properties,
                                                  cl_context_properties name,
                                                  size_t count) noexcept {
  if (properties == nullptr) {
    return 0;
  }
  for (size_t i = 0; i + 1 < count && properties[i] != 0; i += 2) {
    if (properties[i] == name) {
      return properties[i + 1];
    }
  }
  return 0;
}

// The platform that CL_CONTEXT_PLATFORM names in a list of context properties, or null if
// the list is null or names none. The list holds names and values and ends with the name
// zero. No more than `count` of its elements are read: a list an application passes has
// only its terminator, a list held as a copy also has a size.
inline cl_platform_id PlatformOfContextProperties(const cl_context_properties* properties,
                                                  size_t count = SIZE_MAX) noexcept {
  return reinterpret_cast<cl_platform_id>(
      ContextPropertyValue(properties, CL_CONTEXT_PLATFORM, count));
}

// Whether the element at `index` of a list of context properties is the value of
// CL_CONTEXT_PLATFORM, a platform.
inline bool IsContextPlatformValue(const cl_context_properties* properties, size_t index) noexcept {
  return index % 2 == 1 && properties[index - 1] == CL_CONTEXT_PLATFORM;
}

// The OpenGL context in a list of context properties (CL_GL_CONTEXT_KHR), or null if the list
// names none. The list is read as by PlatformOfContextProperties.
inline const void* GlContextOfContextProperties(const cl_context_properties* properties,
                                                size_t count = SIZE_MAX) noexcept {
  return reinterpret_cast<const void*>(ContextPropertyValue(properties, CL_GL_CONTEXT_KHR, count));
}

// Whether the element at `index` of a list of context properties is the value of
// CL_GL_CONTEXT_KHR, an OpenGL context.
inline bool IsContextGlContextValue(const cl_context_properties* properties,
                                    size_t index) noexcept {
  return index % 2 == 1 && properties[index - 1] == CL_GL_CONTEXT_KHR;
}

// Context properties that share an object of another API with the context: an OpenGL context,
// a display or a device context, or a Direct3D, DXVA or VA-API device. The value of such a
// property is a handle of the other API. GITS records only a WGL context, with the OpenGL
// backend (WithOpenGL): CL_GL_CONTEXT_KHR and CL_WGL_HDC_KHR without the display of another
// window system. The names have the values of the Khronos headers, as a platform does not
// include the headers of all of them.
struct InteropContextProperty {
  cl_context_properties Name;
  const char* Text;
  bool WithOpenGL;
};
inline constexpr InteropContextProperty INTEROP_CONTEXT_PROPERTIES[] = {
    {0x2008, "CL_GL_CONTEXT_KHR", true},
    {0x2009, "CL_EGL_DISPLAY_KHR"},
    {0x200A, "CL_GLX_DISPLAY_KHR"},
    {0x200B, "CL_WGL_HDC_KHR", true},
    {0x200C, "CL_CGL_SHAREGROUP_KHR"},
    {0x2025, "CL_CONTEXT_ADAPTER_D3D9_KHR"},
    {0x2026, "CL_CONTEXT_ADAPTER_D3D9EX_KHR"},
    {0x2027, "CL_CONTEXT_ADAPTER_DXVA_KHR"},
    {0x4014, "CL_CONTEXT_D3D10_DEVICE_KHR"},
    {0x401D, "CL_CONTEXT_D3D11_DEVICE_KHR"},
    {0x4026, "CL_CONTEXT_D3D9_DEVICE_INTEL"},
    {0x4072, "CL_CONTEXT_D3D9EX_DEVICE_INTEL"},
    {0x4073, "CL_CONTEXT_DXVA_DEVICE_INTEL"},
    {0x4097, "CL_CONTEXT_VA_API_DISPLAY_INTEL"},
};

// The name of the first property in a list of context properties that shares an object of
// another API with the context (INTEROP_CONTEXT_PROPERTIES) and that GITS does not record, or
// null if there is none. With `withOpenGL`, GITS records the properties of a WGL context. The
// list is read as by PlatformOfContextProperties.
inline const char* InteropContextPropertyName(const cl_context_properties* properties,
                                              size_t count = SIZE_MAX,
                                              bool withOpenGL = false) noexcept {
  if (properties == nullptr) {
    return nullptr;
  }
  for (size_t i = 0; i + 1 < count && properties[i] != 0; i += 2) {
    for (const InteropContextProperty& property : INTEROP_CONTEXT_PROPERTIES) {
      if (properties[i] == property.Name && !(withOpenGL && property.WithOpenGL)) {
        return property.Text;
      }
    }
  }
  return nullptr;
}

} // namespace gits::opencl
