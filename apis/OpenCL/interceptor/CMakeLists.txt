# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/interceptorAuto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/interceptorAuto.def
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

set(HAND_WRITTEN_SRC
  ../common/types/clTypes.h
  interceptorCustom.cpp
  interceptorExports.h
  interceptorExports.cpp
  logging.h
  logging.cpp
  realDriver.cpp
)

add_library(OpenCL_interceptor SHARED
  ${GENERATED_SRC}
  ${HAND_WRITTEN_SRC}
)

add_dependencies(OpenCL_interceptor OpenCL_codegen)

target_link_libraries(OpenCL_interceptor PRIVATE
  OpenCL_dispatch
  OpenCL_types
  log
)

# The library stands in for the real OpenCL library, so it carries its name.
set_target_properties(OpenCL_interceptor PROPERTIES
  OUTPUT_NAME OpenCL
  FOLDER OpenCL
)
