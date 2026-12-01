# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================


add_library(DirectX_frame_loop STATIC)
set(SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR})

set(ROOT_SRC
  ${SRC_DIR}/frameLoopLayerGroup.h
  ${SRC_DIR}/frameLoopLayerGroup.cpp
  ${SRC_DIR}/frameLoopLayer.h
  ${SRC_DIR}/frameLoopLayer.cpp
  ${SRC_DIR}/frameLoopAnalysisLayer.h
  ${SRC_DIR}/frameLoopAnalysisLayer.cpp
  ${SRC_DIR}/frameLoopAnalysisFile.h
  ${SRC_DIR}/frameLoopAnalysisFile.cpp
  ${SRC_DIR}/commandListWritesLayer.h
  ${SRC_DIR}/commandListWritesLayer.cpp
  ${SRC_DIR}/commandListRecordingService.h
  ${SRC_DIR}/commandListRecordingService.cpp
  ${SRC_DIR}/commandListRecordingLayerAuto.h
  ${SRC_DIR}/commandListRecordingLayerAuto.cpp
  ${SRC_DIR}/objectCreationLayerAuto.h
  ${SRC_DIR}/objectCreationLayerAuto.cpp
)
source_group("" FILES ${ROOT_SRC})

set(ALL_SRC
  ${ROOT_SRC}
)

set_auto_generated_property(FILE_LIST ${ALL_SRC})

target_sources(DirectX_frame_loop PRIVATE
  ${ALL_SRC}
)

target_include_directories(DirectX_frame_loop PRIVATE
  ${ARGS_SOURCE_DIR}
)

target_link_libraries(DirectX_frame_loop PRIVATE
  stream
  DirectX_layer_interface
  DirectX_utils
  DirectX_coders
)

set_target_properties(DirectX_frame_loop PROPERTIES FOLDER DirectX/DirectX_layers)
