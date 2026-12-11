# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/encoderLayerAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/encoderLayerAuto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/recorderWrappersAuto.cpp
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

# Linked into the GITS recorder library, which exports GITSRecorderOpenCL.
add_library(OpenCL_recorder STATIC
  ${GENERATED_SRC}
  include/captureManager.h
  include/handleArgumentUpdaters.h
  include/hostMemoryCheck.h
  include/includeDirectories.h
  include/kernelArgKindService.h
  include/programBinaryCapture.h
  include/programBinaryService.h
  include/recorderInterface.h
  include/recorderWrappers.h
  include/unsupportedCommand.h
  captureManager.cpp
  hostMemoryCheck.cpp
  kernelArgKindService.cpp
  programBinaryService.cpp
  recorder.cpp
  recorderWrappersCustom.cpp
  unsupportedCommand.cpp
)

add_dependencies(OpenCL_recorder OpenCL_codegen)

target_include_directories(OpenCL_recorder PUBLIC include)

target_link_libraries(OpenCL_recorder PRIVATE
  OpenCL_dispatch
  OpenCL_layer_interface
  OpenCL_services
  OpenCL_trace
  OpenCL_types
  configuration
  log
  tbb
  xxhash
)

set_target_properties(OpenCL_recorder PROPERTIES FOLDER OpenCL)

# Checks what the recorder keeps about the objects of an application: reference counts,
# also from several threads, what kernel arguments take, the counts of written elements
# and the programs binaries came from. It needs no OpenCL driver and records no stream, so
# it compiles the sources it tests instead of linking the recorder. Run the executable; it
# prints failures and exits non-zero.
add_executable(OpenCL_recorder_services_test
  tests/recorderServicesTest.cpp
  kernelArgKindService.cpp
  programBinaryService.cpp
)
target_include_directories(OpenCL_recorder_services_test PRIVATE include)
target_link_libraries(OpenCL_recorder_services_test PRIVATE
  OpenCL_layer_interface
  OpenCL_services
  configuration
  tbb
  xxhash
)
set_target_properties(OpenCL_recorder_services_test PROPERTIES FOLDER OpenCL)
