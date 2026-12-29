# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Subcapture of a range of kernel launches: the player writes the state the range starts with
# and the commands of the range to a new stream.
add_library(LevelZero_subcapture STATIC
  stateRestorer.h
  stateRestorer.cpp
  stateTracker.h
  stateTracker.cpp
  subcaptureLayer.h
  subcaptureLayer.cpp
)

target_include_directories(LevelZero_subcapture PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(LevelZero_subcapture
  PUBLIC LevelZero_layer_interface stream
  PRIVATE LevelZero_services common log
)

set_target_properties(LevelZero_subcapture PROPERTIES FOLDER LevelZero)
