# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The layer that zeroes new memory, for the recorder and the player
# (OpenCL.Recorder.ZeroMemoryAfterCreation, OpenCL.Player.ZeroMemoryAfterCreation).
add_library(OpenCL_memory_zeroing STATIC
  memoryZeroingLayer.h
  memoryZeroingLayer.cpp
)

add_dependencies(OpenCL_memory_zeroing OpenCL_codegen)

target_include_directories(OpenCL_memory_zeroing PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(OpenCL_memory_zeroing
  PUBLIC OpenCL_layer_interface
  PRIVATE OpenCL_dispatch log
)

set_target_properties(OpenCL_memory_zeroing PROPERTIES FOLDER OpenCL/OpenCL_layers)
