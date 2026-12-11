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
  ../recorder/include/recorderLoader.h
  interceptorExports.h
  interceptorCustom.h
  interceptorCustom.cpp
)

# The loader of the GITS recorder library, compiled into each library that loads it.
set(COMMON_SRC
  ${CMAKE_SOURCE_DIR}/common/legacy/exception.cpp
  ${CMAKE_SOURCE_DIR}/common/legacy/dynamic_linker.cpp
  ${CMAKE_SOURCE_DIR}/common/legacy/gitsLoader.cpp
  ${CMAKE_SOURCE_DIR}/common/legacy/tools_windows.cpp
)
source_group("common" FILES ${COMMON_SRC})

add_library(OpenCL_interceptor SHARED
  ${GENERATED_SRC}
  ${HAND_WRITTEN_SRC}
  ${COMMON_SRC}
)

add_dependencies(OpenCL_interceptor OpenCL_codegen)

target_include_directories(OpenCL_interceptor PRIVATE ../recorder/include)

target_link_libraries(OpenCL_interceptor PRIVATE
  OpenCL_types
  common_interface
  gits_recorder_interface
  log
)

# The library stands in for the real OpenCL library, so it carries its name.
set_target_properties(OpenCL_interceptor PROPERTIES
  OUTPUT_NAME OpenCL
  FOLDER OpenCL
)

if(MSVC)
  install(FILES $<TARGET_PDB_FILE:OpenCL_interceptor>
    DESTINATION Recorder/${OpenCL_INSTALL_SUBDIR} OPTIONAL)
endif()

install(TARGETS OpenCL_interceptor
  RUNTIME DESTINATION Recorder/${OpenCL_INSTALL_SUBDIR}
  LIBRARY DESTINATION Recorder/${OpenCL_INSTALL_SUBDIR})
