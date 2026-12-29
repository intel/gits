# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The layer, which the plugin and its test both use.
add_library(LevelZero_dump_layer STATIC
  dumpLayer.h
  dumpLayer.cpp
)

target_include_directories(LevelZero_dump_layer
PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(LevelZero_dump_layer
PUBLIC
  LevelZero_layer_interface
  LevelZero_services
  common
PRIVATE
  log
  xxhash
)

add_dependencies(LevelZero_dump_layer LevelZero_codegen)
set_target_properties(LevelZero_dump_layer PROPERTIES FOLDER Plugins/LevelZero)

add_library(LevelZero_dump SHARED)
set_target_properties(LevelZero_dump PROPERTIES OUTPUT_NAME plugin PREFIX "")

target_sources(LevelZero_dump
PRIVATE
  ${PLUGINS_DIR}/IPlugin.h
  ${PLUGINS_DIR}/common/pluginUtils.h
  plugin.cpp
  config.yml
)

target_include_directories(LevelZero_dump
PRIVATE
  ${PLUGINS_DIR}
)

target_link_libraries(LevelZero_dump PRIVATE
  LevelZero_dump_layer
  configuration
  yamlcpp
  plugin_utils
)

set_target_properties(LevelZero_dump PROPERTIES FOLDER Plugins/LevelZero)

# Checks the layer with a driver that is a table of fakes. It needs no Level Zero driver. Run
# the executable; it prints failures and exits non-zero.
add_executable(LevelZero_dump_layer_test tests/dumpLayerTest.cpp)
target_link_libraries(LevelZero_dump_layer_test PRIVATE LevelZero_dump_layer log xxhash)
set_target_properties(LevelZero_dump_layer_test PROPERTIES FOLDER Plugins/LevelZero)

if(MSVC)
  install(FILES $<TARGET_PDB_FILE:LevelZero_dump>
    DESTINATION Plugins/LevelZero/dump OPTIONAL)
endif()

install(TARGETS LevelZero_dump
  RUNTIME DESTINATION Plugins/LevelZero/dump
  LIBRARY DESTINATION Plugins/LevelZero/dump)

install(FILES config.yml
  DESTINATION Plugins/LevelZero/dump)
