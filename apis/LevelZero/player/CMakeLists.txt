# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/replayStructuresAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/replayStructuresAuto.cpp
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

add_library(LevelZero_player STATIC
  ${GENERATED_SRC}
  include/replayArguments.h
  include/argumentResolver.h
)

add_dependencies(LevelZero_player LevelZero_codegen)

target_include_directories(LevelZero_player PUBLIC include ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(LevelZero_player PUBLIC
  LevelZero_layer_interface
)

set_target_properties(LevelZero_player PROPERTIES FOLDER LevelZero)

# Checks that the structures a stream holds come back as the driver takes them. It needs no
# Level Zero driver. Run the executable; it prints failures and exits non-zero.
add_executable(LevelZero_player_test
  tests/replayArgumentsTest.cpp
)
target_link_libraries(LevelZero_player_test PRIVATE LevelZero_player)
set_target_properties(LevelZero_player_test PROPERTIES FOLDER LevelZero)
