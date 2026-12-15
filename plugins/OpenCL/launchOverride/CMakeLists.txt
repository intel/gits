# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The layer, which the plugin and its test both use.
add_library(OpenCL_launch_override_layer STATIC
  launchOverrideLayer.h
  launchOverrideLayer.cpp
)

target_include_directories(OpenCL_launch_override_layer
PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(OpenCL_launch_override_layer
PUBLIC
  OpenCL_layer_interface
  common
PRIVATE
  log
)

add_dependencies(OpenCL_launch_override_layer OpenCL_codegen)
set_target_properties(OpenCL_launch_override_layer PROPERTIES FOLDER Plugins/OpenCL)

add_library(OpenCL_launch_override SHARED)
set_target_properties(OpenCL_launch_override PROPERTIES OUTPUT_NAME plugin PREFIX "")

target_sources(OpenCL_launch_override
PRIVATE
  ${PLUGINS_DIR}/IPlugin.h
  ${PLUGINS_DIR}/common/pluginUtils.h
  plugin.cpp
  config.yml
)

target_include_directories(OpenCL_launch_override
PRIVATE
  ${PLUGINS_DIR}
)

target_link_libraries(OpenCL_launch_override PRIVATE
  OpenCL_launch_override_layer
  configuration
  yamlcpp
  plugin_utils
)

set_target_properties(OpenCL_launch_override PROPERTIES FOLDER Plugins/OpenCL)

# Checks the layer without an OpenCL driver. Run the executable; it prints failures and exits
# non-zero.
add_executable(OpenCL_launch_override_layer_test tests/launchOverrideLayerTest.cpp)
target_link_libraries(OpenCL_launch_override_layer_test PRIVATE OpenCL_launch_override_layer log)
set_target_properties(OpenCL_launch_override_layer_test PROPERTIES FOLDER Plugins/OpenCL/OpenCL_tests)

if(MSVC)
  install(FILES $<TARGET_PDB_FILE:OpenCL_launch_override>
    DESTINATION Plugins/OpenCL/launchOverride OPTIONAL)
endif()

install(TARGETS OpenCL_launch_override
  RUNTIME DESTINATION Plugins/OpenCL/launchOverride
  LIBRARY DESTINATION Plugins/OpenCL/launchOverride)

install(FILES config.yml
  DESTINATION Plugins/OpenCL/launchOverride)
