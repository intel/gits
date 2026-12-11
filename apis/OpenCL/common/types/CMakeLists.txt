# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Header-only: clTypes.h, the Khronos OpenCL headers it includes, the generated
# clSupplementaryAuto.h, contextProperties.h and memProperties.h. Targets compiling against it
# must depend on OpenCL_codegen.
add_library(OpenCL_types INTERFACE)
target_include_directories(OpenCL_types INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(OpenCL_types SYSTEM INTERFACE ${OPENCL_HEADERS_DIR})
