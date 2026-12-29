# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The layer, which the plugin and its test both use.
add_library(LevelZero_statistics_layer STATIC
  statisticsLayer.h
  statisticsLayer.cpp
)

target_include_directories(LevelZero_statistics_layer
PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(LevelZero_statistics_layer
PUBLIC
  LevelZero_layer_interface
  common
  plugin_utils
  yamlcpp
)

add_dependencies(LevelZero_statistics_layer LevelZero_codegen)
set_target_properties(LevelZero_statistics_layer PROPERTIES FOLDER Plugins/LevelZero)

add_library(LevelZero_statistics SHARED)
set_target_properties(LevelZero_statistics PROPERTIES OUTPUT_NAME plugin PREFIX "")

target_sources(LevelZero_statistics
PRIVATE
  ${PLUGINS_DIR}/IPlugin.h
  ${PLUGINS_DIR}/common/pluginUtils.h
  plugin.cpp
  config.yml
)

target_include_directories(LevelZero_statistics
PRIVATE
  ${PLUGINS_DIR}
)

target_link_libraries(LevelZero_statistics PRIVATE
  LevelZero_statistics_layer
  configuration
  yamlcpp
  plugin_utils
)

set_target_properties(LevelZero_statistics PROPERTIES FOLDER Plugins/LevelZero)

# Checks the layer with commands made by the test and a message bus of its own. It needs no
# Level Zero driver. Run the executable; it prints failures and exits non-zero.
add_executable(LevelZero_statistics_layer_test tests/statisticsLayerTest.cpp)
target_link_libraries(LevelZero_statistics_layer_test PRIVATE LevelZero_statistics_layer log)
set_target_properties(LevelZero_statistics_layer_test PROPERTIES FOLDER Plugins/LevelZero)

if(MSVC)
  install(FILES $<TARGET_PDB_FILE:LevelZero_statistics>
    DESTINATION Plugins/LevelZero/statistics OPTIONAL)
endif()

install(TARGETS LevelZero_statistics
  RUNTIME DESTINATION Plugins/LevelZero/statistics
  LIBRARY DESTINATION Plugins/LevelZero/statistics)

install(FILES config.yml
  DESTINATION Plugins/LevelZero/statistics)
