# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The layer, which the plugin and its test both use.
add_library(OpenCL_dump_layer STATIC
  dumpLayer.h
  dumpLayer.cpp
  imageFile.h
  imageFile.cpp
)

target_include_directories(OpenCL_dump_layer
PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
PRIVATE
  ${STB_DIR}
)

target_link_libraries(OpenCL_dump_layer
PUBLIC
  OpenCL_layer_interface
  common
PRIVATE
  log
  xxhash
  stb_implementation
)

add_dependencies(OpenCL_dump_layer OpenCL_codegen)
set_target_properties(OpenCL_dump_layer PROPERTIES FOLDER Plugins/OpenCL)

add_library(OpenCL_dump SHARED)
set_target_properties(OpenCL_dump PROPERTIES OUTPUT_NAME plugin PREFIX "")

target_sources(OpenCL_dump
PRIVATE
  ${PLUGINS_DIR}/IPlugin.h
  ${PLUGINS_DIR}/common/pluginUtils.h
  plugin.cpp
  config.yml
)

target_include_directories(OpenCL_dump
PRIVATE
  ${PLUGINS_DIR}
)

target_link_libraries(OpenCL_dump PRIVATE
  OpenCL_dump_layer
  configuration
  yamlcpp
  plugin_utils
)

set_target_properties(OpenCL_dump PROPERTIES FOLDER Plugins/OpenCL)

# Checks the layer with a driver that is a table of fakes. It needs no OpenCL driver. Run the
# executable; it prints failures and exits non-zero.
add_executable(OpenCL_dump_layer_test tests/dumpLayerTest.cpp)
target_link_libraries(OpenCL_dump_layer_test PRIVATE OpenCL_dump_layer log xxhash)
set_target_properties(OpenCL_dump_layer_test PROPERTIES FOLDER Plugins/OpenCL/OpenCL_tests)

if(MSVC)
  install(FILES $<TARGET_PDB_FILE:OpenCL_dump> DESTINATION Plugins/OpenCL/dump OPTIONAL)
endif()

install(TARGETS OpenCL_dump
  RUNTIME DESTINATION Plugins/OpenCL/dump
  LIBRARY DESTINATION Plugins/OpenCL/dump)

install(FILES config.yml
  DESTINATION Plugins/OpenCL/dump)
