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

# Linked into the GITS recorder library, which exports GITSRecorderLevelZero.
add_library(LevelZero_recorder STATIC
  ${GENERATED_SRC}
  include/recorderInterface.h
  include/recorderWrappers.h
  recorder.cpp
  recorderWrappersCustom.cpp
)

add_dependencies(LevelZero_recorder LevelZero_codegen)

target_include_directories(LevelZero_recorder PUBLIC include)

target_link_libraries(LevelZero_recorder PRIVATE
  LevelZero_dispatch
  LevelZero_types
  log
)

set_target_properties(LevelZero_recorder PROPERTIES FOLDER LevelZero)
