# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The layer, which the plugin and its test both use.
add_library(OpenCL_build_options_layer STATIC
  buildOptionsLayer.h
  buildOptionsLayer.cpp
)

target_include_directories(OpenCL_build_options_layer
PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(OpenCL_build_options_layer
PUBLIC
  OpenCL_layer_interface
  common
PRIVATE
  log
)

add_dependencies(OpenCL_build_options_layer OpenCL_codegen)
set_target_properties(OpenCL_build_options_layer PROPERTIES FOLDER Plugins/OpenCL)

add_library(OpenCL_build_options SHARED)
set_target_properties(OpenCL_build_options PROPERTIES OUTPUT_NAME plugin PREFIX "")

target_sources(OpenCL_build_options
PRIVATE
  ${PLUGINS_DIR}/IPlugin.h
  ${PLUGINS_DIR}/common/pluginUtils.h
  plugin.cpp
  config.yml
)

target_include_directories(OpenCL_build_options
PRIVATE
  ${PLUGINS_DIR}
)

target_link_libraries(OpenCL_build_options PRIVATE
  OpenCL_build_options_layer
  configuration
  yamlcpp
  plugin_utils
)

set_target_properties(OpenCL_build_options PROPERTIES FOLDER Plugins/OpenCL)

# Checks the layer without an OpenCL driver. Run the executable; it prints failures and exits
# non-zero.
add_executable(OpenCL_build_options_layer_test tests/buildOptionsLayerTest.cpp)
target_link_libraries(OpenCL_build_options_layer_test PRIVATE OpenCL_build_options_layer log)
set_target_properties(OpenCL_build_options_layer_test PROPERTIES FOLDER Plugins/OpenCL/OpenCL_tests)

if(MSVC)
  install(FILES $<TARGET_PDB_FILE:OpenCL_build_options>
    DESTINATION Plugins/OpenCL/buildOptions OPTIONAL)
endif()

install(TARGETS OpenCL_build_options
  RUNTIME DESTINATION Plugins/OpenCL/buildOptions
  LIBRARY DESTINATION Plugins/OpenCL/buildOptions)

install(FILES config.yml
  DESTINATION Plugins/OpenCL/buildOptions)
