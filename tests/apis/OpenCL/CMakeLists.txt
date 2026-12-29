# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(opencl_dir "${CMAKE_SOURCE_DIR}/apis/OpenCL")
set(coder_tests "${CMAKE_BINARY_DIR}/apis/OpenCL/codegen/commandCodersTestAuto.cpp")
set_source_files_properties("${coder_tests}" PROPERTIES GENERATED TRUE)

gits_add_tests(OpenCL_common_tests OpenCL
  common/layer_interface/commandCodersTest.cpp
  common/layer_interface/commandCodersTest.h
  "${coder_tests}"
  common/services/handleMapServiceTest.cpp
  common/services/svmServiceTest.cpp
  layers/trace/printArgumentsTest.cpp
  subcapture/launchRangeTest.cpp
  subcapture/stateTrackerTest.cpp
  subcapture/subcaptureAnalysisTest.cpp
)
add_dependencies(OpenCL_common_tests OpenCL_codegen)
target_include_directories(OpenCL_common_tests PRIVATE common/layer_interface)
target_link_libraries(OpenCL_common_tests PRIVATE
  OpenCL_services OpenCL_subcapture OpenCL_trace common
)

# The tests supply their own driver lookup and ObjectReleased instead of linking the player.
gits_add_tests(OpenCL_player_tests OpenCL
  player/blockingCallServiceTest.cpp
  player/hostMemoryServiceTest.cpp
  player/platformChoiceTest.cpp
  player/programSubstitutionLayerTest.cpp
  player/replayArgumentsTest.cpp
  player/skippedCommandTest.cpp
  "${opencl_dir}/player/blockingCallService.cpp"
  "${opencl_dir}/player/hostMemoryService.cpp"
  "${opencl_dir}/player/programSubstitutionLayer.cpp"
  "${opencl_dir}/player/skippedCommand.cpp"
)
add_dependencies(OpenCL_player_tests OpenCL_codegen)
target_include_directories(OpenCL_player_tests PRIVATE "${opencl_dir}/player/include")
target_link_libraries(OpenCL_player_tests PRIVATE OpenCL_dispatch OpenCL_services log)

gits_add_tests(OpenCL_recorder_tests OpenCL
  recorder/recorderCallbacksTest.cpp
  recorder/recorderKeysTest.cpp
  recorder/recorderServicesTest.cpp
)

# CaptureManager reads the trace settings once per process. Only the wrappers enable tracing.
gits_add_tests(OpenCL_recorder_wrappers_tests OpenCL recorder/recorderWrappersTest.cpp)
foreach(target IN ITEMS OpenCL_recorder_tests OpenCL_recorder_wrappers_tests)
  add_dependencies(${target} OpenCL_codegen)
  target_link_libraries(${target} PRIVATE
    OpenCL_recorder OpenCL_dispatch OpenCL_services common configuration tbb xxhash
  )
  if(WIN32)
    add_custom_command(TARGET ${target} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_RUNTIME_DLLS:${target}> $<TARGET_FILE_DIR:${target}>
      COMMAND_EXPAND_LISTS
    )
  endif()
endforeach()
