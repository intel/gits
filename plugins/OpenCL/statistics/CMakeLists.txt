# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

add_library(OpenCL_statistics SHARED)
set_target_properties(OpenCL_statistics PROPERTIES OUTPUT_NAME plugin PREFIX "")

target_sources(OpenCL_statistics
PRIVATE
  ${PLUGINS_DIR}/IPlugin.h
  ${PLUGINS_DIR}/common/pluginUtils.h
  plugin.cpp
  statisticsLayer.h
  statisticsLayer.cpp
  config.yml
)

target_include_directories(OpenCL_statistics
PRIVATE
  ${PLUGINS_DIR}
  ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(OpenCL_statistics PRIVATE
  OpenCL_layer_interface
  configuration
  yamlcpp
  plugin_utils
)

add_dependencies(OpenCL_statistics OpenCL_codegen)

set_target_properties(OpenCL_statistics PROPERTIES FOLDER Plugins/OpenCL)

if(MSVC)
  install(FILES $<TARGET_PDB_FILE:OpenCL_statistics> DESTINATION Plugins/OpenCL/statistics OPTIONAL)
endif()

install(TARGETS OpenCL_statistics
  RUNTIME DESTINATION Plugins/OpenCL/statistics
  LIBRARY DESTINATION Plugins/OpenCL/statistics)

install(FILES config.yml
  DESTINATION Plugins/OpenCL/statistics)
