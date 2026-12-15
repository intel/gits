# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The layer, which the plugin and its test both use.
add_library(OpenCL_dump_programs_layer STATIC
  dumpProgramsLayer.h
  dumpProgramsLayer.cpp
)

target_include_directories(OpenCL_dump_programs_layer
PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(OpenCL_dump_programs_layer
PUBLIC
  OpenCL_layer_interface
  common
PRIVATE
  log
)

add_dependencies(OpenCL_dump_programs_layer OpenCL_codegen)
set_target_properties(OpenCL_dump_programs_layer PROPERTIES FOLDER Plugins/OpenCL)

add_library(OpenCL_dump_programs SHARED)
set_target_properties(OpenCL_dump_programs PROPERTIES OUTPUT_NAME plugin PREFIX "")

target_sources(OpenCL_dump_programs
PRIVATE
  ${PLUGINS_DIR}/IPlugin.h
  ${PLUGINS_DIR}/common/pluginUtils.h
  plugin.cpp
  config.yml
)

target_include_directories(OpenCL_dump_programs
PRIVATE
  ${PLUGINS_DIR}
)

target_link_libraries(OpenCL_dump_programs PRIVATE
  OpenCL_dump_programs_layer
  configuration
  yamlcpp
  plugin_utils
)

set_target_properties(OpenCL_dump_programs PROPERTIES FOLDER Plugins/OpenCL)

# Checks the layer without an OpenCL driver. Run the executable; it prints failures and exits
# non-zero.
add_executable(OpenCL_dump_programs_layer_test tests/dumpProgramsLayerTest.cpp)
target_link_libraries(OpenCL_dump_programs_layer_test PRIVATE OpenCL_dump_programs_layer log)
set_target_properties(OpenCL_dump_programs_layer_test PROPERTIES FOLDER Plugins/OpenCL/OpenCL_tests)

if(MSVC)
  install(FILES $<TARGET_PDB_FILE:OpenCL_dump_programs>
    DESTINATION Plugins/OpenCL/dumpPrograms OPTIONAL)
endif()

install(TARGETS OpenCL_dump_programs
  RUNTIME DESTINATION Plugins/OpenCL/dumpPrograms
  LIBRARY DESTINATION Plugins/OpenCL/dumpPrograms)

install(FILES config.yml
  DESTINATION Plugins/OpenCL/dumpPrograms)
