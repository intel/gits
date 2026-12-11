# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(CL_XML_PATH ${OPENCL_DOCS_ROOT}/xml/cl.xml)

if(MSVC)
  add_compile_options(/W4)
endif()

add_subdirectory(codegen)
add_subdirectory(common/types)
add_subdirectory(common/dispatch)
add_subdirectory(common/layer_interface)
add_subdirectory(common/services)
add_subdirectory(layers/trace)
add_subdirectory(layers/memoryZeroing)
add_subdirectory(recorder)
add_subdirectory(interceptor)
add_subdirectory(layer)
add_subdirectory(subcapture)
add_subdirectory(player)
