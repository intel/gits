# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/layerDispatchAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/layerAuto.def
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

# The loader of the GITS recorder library, compiled into each library that loads it.
set(COMMON_SRC
  ${CMAKE_SOURCE_DIR}/common/legacy/exception.cpp
  ${CMAKE_SOURCE_DIR}/common/legacy/dynamic_linker.cpp
  ${CMAKE_SOURCE_DIR}/common/legacy/gitsLoader.cpp
  ${CMAKE_SOURCE_DIR}/common/legacy/tools_windows.cpp
)
source_group("common" FILES ${COMMON_SRC})

add_library(OpenCL_layer SHARED
  ${GENERATED_SRC}
  ../common/types/clTypes.h
  ../recorder/include/recorderLoader.h
  layerCustom.cpp
  ${COMMON_SRC}
)

add_dependencies(OpenCL_layer OpenCL_codegen)

target_include_directories(OpenCL_layer PRIVATE ../recorder/include)

target_link_libraries(OpenCL_layer PRIVATE
  OpenCL_types
  common_interface
  gits_recorder_interface
  log
)

set_target_properties(OpenCL_layer PROPERTIES
  OUTPUT_NAME ClLayer_opencl_GITS_recorder
  FOLDER OpenCL
)

if(MSVC)
  install(FILES $<TARGET_PDB_FILE:OpenCL_layer>
    DESTINATION Recorder/${OpenCLLayer_INSTALL_SUBDIR} OPTIONAL)
endif()

install(TARGETS OpenCL_layer
  RUNTIME DESTINATION Recorder/${OpenCLLayer_INSTALL_SUBDIR}
  LIBRARY DESTINATION Recorder/${OpenCLLayer_INSTALL_SUBDIR})