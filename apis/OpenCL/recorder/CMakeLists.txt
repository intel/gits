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
  include/applicationCallback.h
  include/captureManager.h
  include/handleArgumentUpdaters.h
  include/hostMemoryCheck.h
  include/hostPtrMemoryCapture.h
  include/hostPtrObjectService.h
  include/includeDirectories.h
  include/kernelArgKindService.h
  include/programBinaryCapture.h
  include/programBinaryService.h
  include/recorderInterface.h
  include/recorderWrappers.h
  include/unsupportedCommand.h
  include/usmCallReservations.h
  include/usmMemoryCapture.h
  include/usmMemoryService.h
  applicationCallback.cpp
  captureManager.cpp
  externalHandleCapture.cpp
  glObjectCapture.cpp
  hostMemoryCheck.cpp
  hostPtrMemoryCapture.cpp
  hostPtrObjectService.cpp
  kernelArgKindService.cpp
  programBinaryService.cpp
  recorder.cpp
  recorderWrappersCustom.cpp
  unsupportedCommand.cpp
  usmMemoryCapture.cpp
  usmMemoryService.cpp
)

add_dependencies(OpenCL_recorder OpenCL_codegen)

target_include_directories(OpenCL_recorder PUBLIC include)

target_link_libraries(OpenCL_recorder PRIVATE
  OpenCL_dispatch
  OpenCL_layer_interface
  OpenCL_memory_zeroing
  OpenCL_services
  OpenCL_trace
  OpenCL_types
  configuration
  log
  tbb
  xxhash
)

set_target_properties(OpenCL_recorder PROPERTIES FOLDER OpenCL)
