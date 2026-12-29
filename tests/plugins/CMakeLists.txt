# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(PLUGINS_DIR "${CMAKE_SOURCE_DIR}/plugins")

if(TARGET plugin_utils)
  gits_add_tests(plugin_utils_tests common common/benchmarkWriterTest.cpp)
  target_link_libraries(plugin_utils_tests PRIVATE plugin_utils)
endif()

if(TARGET OpenCL_benchmark_layer AND TARGET OpenCL_build_options_layer AND
   TARGET OpenCL_dump_programs_layer AND TARGET OpenCL_launch_override_layer AND
   TARGET OpenCL_statistics_layer)
  gits_add_tests(OpenCL_plugin_tests OpenCL
    OpenCL/benchmark/benchmarkLayerTest.cpp
    OpenCL/buildOptions/buildOptionsLayerTest.cpp
    OpenCL/dumpPrograms/dumpProgramsLayerTest.cpp
    OpenCL/launchOverride/launchOverrideLayerTest.cpp
    OpenCL/statistics/statisticsLayerTest.cpp
  )
  add_dependencies(OpenCL_plugin_tests OpenCL_codegen)
  target_link_libraries(OpenCL_plugin_tests PRIVATE
    OpenCL_benchmark_layer
    OpenCL_build_options_layer
    OpenCL_dump_programs_layer
    OpenCL_launch_override_layer
    OpenCL_statistics_layer
    log
  )
endif()

# The dump tests replace the process-wide allocation functions to track host memory releases.
if(TARGET OpenCL_dump_layer)
  gits_add_tests(OpenCL_dump_tests OpenCL OpenCL/dump/dumpLayerTest.cpp)
  add_dependencies(OpenCL_dump_tests OpenCL_codegen)
  target_link_libraries(OpenCL_dump_tests PRIVATE OpenCL_dump_layer log xxhash)
endif()

if(TARGET OpenGL_benchmark AND TARGET OpenGL_statistics)
  set(STATISTICS_DIR "${PLUGINS_DIR}/OpenGL/statistics")
  set_source_files_properties(${STATISTICS_DIR}/statisticsLayerAuto.cpp PROPERTIES GENERATED TRUE)
  gits_add_tests(OpenGL_plugin_tests OpenGL
    OpenGL/benchmark/cpuFrameBenchmarkServiceTest.cpp
    OpenGL/statistics/statisticsServiceTest.cpp
    ${PLUGINS_DIR}/OpenGL/benchmark/cpuFrameBenchmarkService.cpp
    ${STATISTICS_DIR}/statisticsLayerAuto.cpp
    ${STATISTICS_DIR}/statisticsLayerCustom.cpp
    ${STATISTICS_DIR}/statisticsService.cpp
  )
  target_include_directories(OpenGL_plugin_tests PRIVATE
    ${PLUGINS_DIR}/OpenGL/benchmark
    ${STATISTICS_DIR}
  )
  target_link_libraries(OpenGL_plugin_tests PRIVATE
    OpenGL_layer_interface
    configuration
    plugin_utils
    tbb
  )
  add_dependencies(OpenGL_plugin_tests OpenGL_codegen)
  if(WIN32)
    add_custom_command(TARGET OpenGL_plugin_tests POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_RUNTIME_DLLS:OpenGL_plugin_tests> $<TARGET_FILE_DIR:OpenGL_plugin_tests>
      COMMAND_EXPAND_LISTS
    )
  endif()
endif()

if(TARGET Vulkan_benchmark)
  gits_add_tests(Vulkan_plugin_tests Vulkan
    Vulkan/benchmark/cpuFrameBenchmarkServiceTest.cpp
    ${PLUGINS_DIR}/Vulkan/benchmark/services/cpuFrameBenchmarkService.cpp
  )
  target_include_directories(Vulkan_plugin_tests PRIVATE ${PLUGINS_DIR}/Vulkan/benchmark/services)
  target_link_libraries(Vulkan_plugin_tests PRIVATE plugin_utils)
endif()

if(TARGET LevelZero_benchmark_layer AND TARGET LevelZero_statistics_layer)
  gits_add_tests(LevelZero_plugin_tests LevelZero
    LevelZero/benchmark/benchmarkLayerTest.cpp
    LevelZero/statistics/statisticsLayerTest.cpp
  )
  add_dependencies(LevelZero_plugin_tests LevelZero_codegen)
  target_link_libraries(LevelZero_plugin_tests PRIVATE
    LevelZero_benchmark_layer LevelZero_statistics_layer log
  )
endif()

if(TARGET LevelZero_dump_layer)
  gits_add_tests(LevelZero_dump_tests LevelZero LevelZero/dump/dumpLayerTest.cpp)
  add_dependencies(LevelZero_dump_tests LevelZero_codegen)
  target_link_libraries(LevelZero_dump_tests PRIVATE LevelZero_dump_layer log xxhash)
endif()
