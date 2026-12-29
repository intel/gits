# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

if(NOT DEFINED CATCH2_SOURCE_DIR)
  add_thirdparty_arg("--with-catch2")
  set(CATCH2_SOURCE_DIR "${CMAKE_SOURCE_DIR}/third_party/Catch2")
endif()
