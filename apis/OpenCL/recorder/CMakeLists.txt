# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/recorderWrappersAuto.cpp
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

# Linked into the GITS recorder library, which exports GITSRecorderOpenCL.
add_library(OpenCL_recorder STATIC
  ${GENERATED_SRC}
  include/recorderInterface.h
  include/recorderWrappers.h
  recorder.cpp
  recorderWrappersCustom.cpp
)

add_dependencies(OpenCL_recorder OpenCL_codegen)

target_include_directories(OpenCL_recorder PUBLIC include)

target_link_libraries(OpenCL_recorder PRIVATE
  OpenCL_dispatch
  OpenCL_types
  log
)

set_target_properties(OpenCL_recorder PROPERTIES FOLDER OpenCL)
