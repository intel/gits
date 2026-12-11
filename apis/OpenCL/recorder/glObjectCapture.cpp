// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "handleArgumentUpdaters.h"

#include "clDispatchAuto.h"

#include <string>
#include <vector>

namespace gits::opencl {

const void* GlContextOf(cl_context context) {
  if (context == nullptr) {
    return nullptr;
  }
  const auto getContextInfo = g_DispatchTable.clGetContextInfo.load(std::memory_order_acquire);
  size_t size = 0;
  if (getContextInfo(context, CL_CONTEXT_PROPERTIES, 0, nullptr, &size) != CL_SUCCESS ||
      size < sizeof(cl_context_properties)) {
    return nullptr;
  }
  std::vector<cl_context_properties> properties(size / sizeof(cl_context_properties));
  if (getContextInfo(context, CL_CONTEXT_PROPERTIES, size, properties.data(), nullptr) !=
      CL_SUCCESS) {
    return nullptr;
  }
  return GlContextOfContextProperties(properties.data(), properties.size());
}

void RefuseUnrecordedGlObject(
    const char* command, const char* name, uint64_t value, GITSKey key, bool succeeded) {
  if (value == 0 || key != 0 || !succeeded) {
    return;
  }
  RefuseForStream(command,
                  std::string(command) + " succeeded with the object of OpenGL " +
                      std::to_string(value) + " (" + name +
                      "), which the OpenGL recorder of GITS did not record in the OpenGL "
                      "context of the OpenCL context. Record the application with the OpenGL "
                      "interceptor of GITS as well, from its start.",
                  "is given to the trace and plugins as usual");
}

} // namespace gits::opencl
