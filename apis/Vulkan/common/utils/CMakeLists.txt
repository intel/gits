# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

add_library(Vulkan_utils STATIC)

set(SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR})

set_source_files_properties(${SRC_DIR}/featureAccessorsAuto.h PROPERTIES GENERATED 1)

target_sources(Vulkan_utils
PRIVATE
  ${SRC_DIR}/pluginService.h
  ${SRC_DIR}/pluginService.cpp
  ${SRC_DIR}/suppressNames.h
  ${SRC_DIR}/featureAccessorsAuto.h
  ${SRC_DIR}/formatBlockInfo.h
  ${SRC_DIR}/formatBlockInfo.cpp
)

target_include_directories(Vulkan_utils
PUBLIC
  ${SRC_DIR}
  ${CMAKE_SOURCE_DIR}/plugins
)

target_link_libraries(Vulkan_utils
PUBLIC
  configuration
  common
  Vulkan_layer_interface
PRIVATE
  yamlcpp
)

add_dependencies(Vulkan_utils config_codegen Vulkan_codegen)

set_target_properties(Vulkan_utils PROPERTIES FOLDER Vulkan/Vulkan_common)
