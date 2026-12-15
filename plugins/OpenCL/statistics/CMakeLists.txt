# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The layer, which the plugin and its test both use.
add_library(OpenCL_statistics_layer STATIC
  statisticsLayer.h
  statisticsLayer.cpp
)

target_include_directories(OpenCL_statistics_layer
PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(OpenCL_statistics_layer
PUBLIC
  OpenCL_layer_interface
  common
  plugin_utils
  yamlcpp
)

add_dependencies(OpenCL_statistics_layer OpenCL_codegen)
set_target_properties(OpenCL_statistics_layer PROPERTIES FOLDER Plugins/OpenCL)

add_library(OpenCL_statistics SHARED)
set_target_properties(OpenCL_statistics PROPERTIES OUTPUT_NAME plugin PREFIX "")

target_sources(OpenCL_statistics
PRIVATE
  ${PLUGINS_DIR}/IPlugin.h
  ${PLUGINS_DIR}/common/pluginUtils.h
  plugin.cpp
  config.yml
)

target_include_directories(OpenCL_statistics
PRIVATE
  ${PLUGINS_DIR}
)

target_link_libraries(OpenCL_statistics PRIVATE
  OpenCL_statistics_layer
  configuration
  yamlcpp
  plugin_utils
)

set_target_properties(OpenCL_statistics PROPERTIES FOLDER Plugins/OpenCL)

# Checks the layer with commands made by the test and a message bus of its own. It needs no
# OpenCL driver. Run the executable; it prints failures and exits non-zero.
add_executable(OpenCL_statistics_layer_test tests/statisticsLayerTest.cpp)
target_link_libraries(OpenCL_statistics_layer_test PRIVATE OpenCL_statistics_layer log)
set_target_properties(OpenCL_statistics_layer_test PROPERTIES FOLDER Plugins/OpenCL/OpenCL_tests)

if(MSVC)
  install(FILES $<TARGET_PDB_FILE:OpenCL_statistics> DESTINATION Plugins/OpenCL/statistics OPTIONAL)
endif()

install(TARGETS OpenCL_statistics
  RUNTIME DESTINATION Plugins/OpenCL/statistics
  LIBRARY DESTINATION Plugins/OpenCL/statistics)

install(FILES config.yml
  DESTINATION Plugins/OpenCL/statistics)
