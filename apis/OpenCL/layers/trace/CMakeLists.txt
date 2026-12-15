# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/printEnumsAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/traceLayerAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/traceLayerAuto.cpp
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

# The layer that writes the commands to the trace files, for the recorder and the player.
add_library(OpenCL_trace STATIC
  ${GENERATED_SRC}
  commandPrinter.h
  commandPrinter.cpp
  printArguments.h
  traceLayerCustom.cpp
  traceLayerGroup.h
  traceLayerGroup.cpp
)

add_dependencies(OpenCL_trace OpenCL_codegen)

target_include_directories(OpenCL_trace PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(OpenCL_trace
  PUBLIC OpenCL_layer_interface fastOutput
  PRIVATE configuration
)

set_target_properties(OpenCL_trace PROPERTIES FOLDER OpenCL/OpenCL_layers)

# Checks how the trace prints values the registry names, without an OpenCL driver. Run the
# executable; it prints failures and exits non-zero.
add_executable(OpenCL_print_arguments_test tests/printArgumentsTest.cpp)
target_include_directories(OpenCL_print_arguments_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(OpenCL_print_arguments_test PRIVATE OpenCL_layer_interface fastOutput common)
add_dependencies(OpenCL_print_arguments_test OpenCL_codegen)
set_target_properties(OpenCL_print_arguments_test PROPERTIES FOLDER OpenCL/OpenCL_tests)
