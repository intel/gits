# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/zeDispatchAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/zeDispatchAuto.cpp
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

# Embed the object in each owner's binary alongside its dispatch::GetRealFunction.
add_library(LevelZero_dispatch OBJECT
  ${GENERATED_SRC}
  makePluginDriver.h
  realFunctions.h
)
add_dependencies(LevelZero_dispatch LevelZero_codegen)
target_include_directories(LevelZero_dispatch PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(LevelZero_dispatch PUBLIC LevelZero_types PRIVATE log)
set_target_properties(LevelZero_dispatch PROPERTIES FOLDER LevelZero)
