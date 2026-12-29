# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The layer, which the plugin and its test both use.
add_library(OpenCL_benchmark_layer STATIC
  config.h
  benchmarkLayer.h
  benchmarkLayer.cpp
  cpuLaunchBenchmarkService.h
  cpuLaunchBenchmarkService.cpp
)

target_include_directories(OpenCL_benchmark_layer
PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(OpenCL_benchmark_layer
PUBLIC
  OpenCL_layer_interface
  common
  plugin_utils
PRIVATE
  log
)

add_dependencies(OpenCL_benchmark_layer OpenCL_codegen)
set_target_properties(OpenCL_benchmark_layer PROPERTIES FOLDER Plugins/OpenCL)

add_library(OpenCL_benchmark SHARED)
set_target_properties(OpenCL_benchmark PROPERTIES OUTPUT_NAME plugin PREFIX "")

target_sources(OpenCL_benchmark
PRIVATE
  ${PLUGINS_DIR}/IPlugin.h
  ${PLUGINS_DIR}/common/pluginUtils.h
  plugin.cpp
  config.yml
)

target_include_directories(OpenCL_benchmark
PRIVATE
  ${PLUGINS_DIR}
)

target_link_libraries(OpenCL_benchmark PRIVATE
  OpenCL_benchmark_layer
  configuration
  yamlcpp
  plugin_utils
)

set_target_properties(OpenCL_benchmark PROPERTIES FOLDER Plugins/OpenCL)

if(MSVC)
  install(FILES $<TARGET_PDB_FILE:OpenCL_benchmark> DESTINATION Plugins/OpenCL/benchmark OPTIONAL)
endif()

install(TARGETS OpenCL_benchmark
  RUNTIME DESTINATION Plugins/OpenCL/benchmark
  LIBRARY DESTINATION Plugins/OpenCL/benchmark)

install(FILES config.yml
  DESTINATION Plugins/OpenCL/benchmark)
