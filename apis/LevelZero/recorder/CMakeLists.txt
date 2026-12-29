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

# Linked into the GITS recorder library, which exports GITSRecorderLevelZero.
add_library(LevelZero_recorder STATIC
  ${GENERATED_SRC}
  include/captureManager.h
  include/externalHandleCapture.h
  include/handleArgumentUpdaters.h
  include/handleKeyService.h
  include/recorderInterface.h
  include/recorderWrappers.h
  include/unsupportedCommand.h
  include/usmListWrites.h
  include/usmMemoryCapture.h
  include/usmMemoryService.h
  captureManager.cpp
  externalHandleCapture.cpp
  externalHandleExport.cpp
  handleKeyService.cpp
  recorder.cpp
  recorderWrappersCustom.cpp
  unsupportedCommand.cpp
  usmMemoryCapture.cpp
  usmMemoryService.cpp
)

add_dependencies(LevelZero_recorder LevelZero_codegen)

target_include_directories(LevelZero_recorder PUBLIC include)

target_link_libraries(LevelZero_recorder PRIVATE
  LevelZero_dispatch
  LevelZero_layer_interface
  LevelZero_services
  LevelZero_trace
  LevelZero_types
  configuration
  log
  tbb
  xxhash
)

set_target_properties(LevelZero_recorder PROPERTIES FOLDER LevelZero)
