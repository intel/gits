# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/printEnumsAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/printStructuresAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/printStructuresAuto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/traceLayerAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/traceLayerAuto.cpp
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

# The layer that writes the commands to the trace files, for the recorder and the player.
add_library(LevelZero_trace STATIC
  ${GENERATED_SRC}
  commandPrinter.h
  commandPrinter.cpp
  printArguments.h
  traceLayerCustom.cpp
  traceLayerGroup.h
  traceLayerGroup.cpp
)

add_dependencies(LevelZero_trace LevelZero_codegen)

target_include_directories(LevelZero_trace PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(LevelZero_trace
  PUBLIC LevelZero_layer_interface fastOutput
  PRIVATE configuration
)

set_target_properties(LevelZero_trace PROPERTIES FOLDER LevelZero)

# Checks how the trace prints arguments and commands, without a Level Zero driver. Run the
# executable; it prints failures and exits non-zero.
add_executable(LevelZero_print_arguments_test tests/printArgumentsTest.cpp)
target_link_libraries(LevelZero_print_arguments_test PRIVATE LevelZero_trace common)
set_target_properties(LevelZero_print_arguments_test PROPERTIES FOLDER LevelZero)