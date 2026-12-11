# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

add_library(plugin_utils STATIC)

target_sources(plugin_utils
PRIVATE
  benchmarkWriter.h
  benchmarkWriter.cpp
  pluginUtils.h
  pluginUtils.cpp
  statisticsWriter.h
  statisticsWriter.cpp
)

target_include_directories(plugin_utils
PUBLIC
  ${CMAKE_CURRENT_SOURCE_DIR}
  ${PLUGINS_DIR}/common
)

target_link_libraries(plugin_utils
PUBLIC
  yamlcpp
  log
  common
)

set_target_properties(plugin_utils PROPERTIES FOLDER Plugins/common)

# Checks how the benchmark plugins of several APIs share their files, with a message bus of its
# own. Run the executable; it prints failures and exits non-zero.
add_executable(plugin_utils_benchmark_writer_test tests/benchmarkWriterTest.cpp)
target_link_libraries(plugin_utils_benchmark_writer_test PRIVATE plugin_utils)
set_target_properties(plugin_utils_benchmark_writer_test PROPERTIES FOLDER Plugins/common)
