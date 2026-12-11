# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

if(NOT DEFINED OPENCL_DOCS_ROOT)
  add_thirdparty_arg("--with-cldocs")
  set(OPENCL_DOCS_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/OpenCL-Docs")
endif()
