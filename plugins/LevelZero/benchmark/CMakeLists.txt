# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The layer, which the plugin and its test both use.
add_library(LevelZero_benchmark_layer STATIC
  config.h
  benchmarkLayer.h
  benchmarkLayer.cpp
  cpuLaunchBenchmarkService.h
  cpuLaunchBenchmarkService.cpp
)

target_include_directories(LevelZero_benchmark_layer
PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(LevelZero_benchmark_layer
PUBLIC
  LevelZero_layer_interface
  common
  plugin_utils
PRIVATE
  log
)

add_dependencies(LevelZero_benchmark_layer LevelZero_codegen)
set_target_properties(LevelZero_benchmark_layer PROPERTIES FOLDER Plugins/LevelZero)

add_library(LevelZero_benchmark SHARED)
set_target_properties(LevelZero_benchmark PROPERTIES OUTPUT_NAME plugin PREFIX "")

target_sources(LevelZero_benchmark
PRIVATE
  ${PLUGINS_DIR}/IPlugin.h
  ${PLUGINS_DIR}/common/pluginUtils.h
  plugin.cpp
  config.yml
)

target_include_directories(LevelZero_benchmark
PRIVATE
  ${PLUGINS_DIR}
)

target_link_libraries(LevelZero_benchmark PRIVATE
  LevelZero_benchmark_layer
  configuration
  yamlcpp
  plugin_utils
)

set_target_properties(LevelZero_benchmark PROPERTIES FOLDER Plugins/LevelZero)

# Checks the layer with commands made by the test, and the services with times of its choosing.
# It needs no Level Zero driver. Run the executable; it prints failures and exits non-zero.
add_executable(LevelZero_benchmark_layer_test tests/benchmarkLayerTest.cpp)
target_link_libraries(LevelZero_benchmark_layer_test PRIVATE LevelZero_benchmark_layer log)
set_target_properties(LevelZero_benchmark_layer_test PROPERTIES FOLDER Plugins/LevelZero)

if(MSVC)
  install(FILES $<TARGET_PDB_FILE:LevelZero_benchmark>
    DESTINATION Plugins/LevelZero/benchmark OPTIONAL)
endif()

install(TARGETS LevelZero_benchmark
  RUNTIME DESTINATION Plugins/LevelZero/benchmark
  LIBRARY DESTINATION Plugins/LevelZero/benchmark)

install(FILES config.yml
  DESTINATION Plugins/LevelZero/benchmark)
