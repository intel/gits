# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# Subcapture of a range of kernel launches of a stream with OpenCL only: the player writes the
# state the range starts with and the commands of the range to a new stream.
set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/objectVisitorAuto.cpp
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

add_library(OpenCL_subcapture STATIC
  ${GENERATED_SRC}
  launchRange.h
  launchRange.cpp
  objectVisitor.h
  stateRestorer.h
  stateRestorer.cpp
  stateTracker.h
  stateTracker.cpp
  subcaptureAnalysis.h
  subcaptureAnalysis.cpp
  subcaptureLayer.h
  subcaptureLayer.cpp
)

add_dependencies(OpenCL_subcapture OpenCL_codegen)

target_include_directories(OpenCL_subcapture PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(OpenCL_subcapture
  PUBLIC OpenCL_layer_interface configuration stream
  PRIVATE OpenCL_dispatch OpenCL_services common log yamlcpp
)

set_target_properties(OpenCL_subcapture PROPERTIES FOLDER OpenCL)

# Checks the range of launches a subcapture keeps. It needs no OpenCL driver. Run the
# executable; it prints failures and exits non-zero.
add_executable(OpenCL_launch_range_test
  tests/launchRangeTest.cpp
)
target_link_libraries(OpenCL_launch_range_test PRIVATE OpenCL_subcapture)
set_target_properties(OpenCL_launch_range_test PROPERTIES FOLDER OpenCL/OpenCL_tests)

# Checks which commands the state restore of a subcapture writes again. It needs no OpenCL
# driver. Run the executable; it prints failures and exits non-zero.
add_executable(OpenCL_state_tracker_test
  tests/stateTrackerTest.cpp
)
target_link_libraries(OpenCL_state_tracker_test PRIVATE OpenCL_subcapture)
set_target_properties(OpenCL_state_tracker_test PROPERTIES FOLDER OpenCL/OpenCL_tests)

# Checks the analysis file of a subcapture. It needs no OpenCL driver. Run the executable; it
# prints failures and exits non-zero.
add_executable(OpenCL_subcapture_analysis_test
  tests/subcaptureAnalysisTest.cpp
)
target_link_libraries(OpenCL_subcapture_analysis_test
  PRIVATE OpenCL_subcapture configuration stream
)
set_target_properties(OpenCL_subcapture_analysis_test PROPERTIES FOLDER OpenCL/OpenCL_tests)
