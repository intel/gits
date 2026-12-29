# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(level_zero_dir "${CMAKE_SOURCE_DIR}/apis/LevelZero")
set(coder_tests "${CMAKE_BINARY_DIR}/apis/LevelZero/codegen/commandCodersTestAuto.cpp")
set_source_files_properties("${coder_tests}" PROPERTIES GENERATED TRUE)

gits_add_tests(LevelZero_common_tests LevelZero
  common/layer_interface/commandCodersTest.cpp
  common/layer_interface/commandCodersTest.h
  "${coder_tests}"
  layers/trace/printArgumentsTest.cpp
)
add_dependencies(LevelZero_common_tests LevelZero_codegen)
target_include_directories(LevelZero_common_tests PRIVATE common/layer_interface)
target_link_libraries(LevelZero_common_tests PRIVATE
  LevelZero_layer_interface LevelZero_trace common
)

gits_add_tests(LevelZero_player_tests LevelZero player/replayArgumentsTest.cpp)
add_dependencies(LevelZero_player_tests LevelZero_codegen)
target_link_libraries(LevelZero_player_tests PRIVATE
  LevelZero_player LevelZero_dispatch configuration
)

# The tests compile the services instead of linking the recorder.
gits_add_tests(LevelZero_recorder_tests LevelZero
  recorder/recorderServicesTest.cpp
  "${level_zero_dir}/recorder/externalHandleCapture.cpp"
  "${level_zero_dir}/recorder/handleKeyService.cpp"
  "${level_zero_dir}/recorder/usmMemoryService.cpp"
)
add_dependencies(LevelZero_recorder_tests LevelZero_codegen)
target_include_directories(LevelZero_recorder_tests PRIVATE
  "${level_zero_dir}/recorder" "${level_zero_dir}/recorder/include"
)
target_link_libraries(LevelZero_recorder_tests PRIVATE
  LevelZero_layer_interface configuration xxhash
)

gits_add_tests(LevelZero_subcapture_tests LevelZero subcapture/subcaptureTest.cpp)
add_dependencies(LevelZero_subcapture_tests LevelZero_codegen)
target_link_libraries(LevelZero_subcapture_tests PRIVATE LevelZero_subcapture configuration stream)
