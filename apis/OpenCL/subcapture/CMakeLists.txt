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
