# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/commandIdsAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/commandIndexAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/commandsAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/commandCodersAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/commandCodersAuto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/commandSerializersAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/commandSerializersAuto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/handleTypeIndexAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/layerAuto.h
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

# What the recorder and the player share about the commands of a stream: the
# command classes, their layout in a stream and the layer interface.
add_library(OpenCL_layer_interface STATIC
  ${GENERATED_SRC}
  argumentCoders.h
  arguments.h
  buildOptions.h
  command.h
  commandsCustom.h
  glObjects.h
  imageSize.h
  launchNumbering.h
  pluginDriver.h
  layerBase.h
  programFiles.h
  programFiles.cpp
)

add_dependencies(OpenCL_layer_interface OpenCL_codegen)

target_include_directories(OpenCL_layer_interface PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(OpenCL_layer_interface PUBLIC
  OpenCL_types
  stream
PRIVATE
  xxhash
)

set_target_properties(OpenCL_layer_interface PROPERTIES FOLDER OpenCL/OpenCL_common)
