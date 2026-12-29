# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

if(NOT DEFINED LEVEL_ZERO_ROOT)
  add_thirdparty_arg("--with-level-zero")
  set(LEVEL_ZERO_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/third_party/level-zero")
endif()
