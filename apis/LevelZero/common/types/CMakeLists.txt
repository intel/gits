# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Header-only: zeTypes.h and the Level Zero loader headers it includes.
add_library(LevelZero_types INTERFACE)
target_include_directories(LevelZero_types INTERFACE ${CMAKE_CURRENT_SOURCE_DIR})
target_include_directories(LevelZero_types SYSTEM INTERFACE ${LEVEL_ZERO_ROOT}/include)
