# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(STAMP_FILE ${CMAKE_CURRENT_BINARY_DIR}/LevelZero_codegen.stamp)

if(WITH_TESTS)
  set(CODER_TESTS "${CMAKE_CURRENT_BINARY_DIR}/commandCodersTestAuto.cpp")
  set(CODER_TEST_ARGS --coder-tests "${CODER_TESTS}")
endif()
add_custom_target(LevelZero_codegen DEPENDS ${STAMP_FILE} ${CODER_TESTS})
set_target_properties(LevelZero_codegen PROPERTIES FOLDER LevelZero)

set(SCRIPTS_SRC
  annotation_overrides.py
  command_ids.py
  command_support.py
  ddi_tables.py
  generator.py
  generator_dispatch.py
  generator_helpers.py
  generator_interceptor.py
  generator_layer_interface.py
  generator_player.py
  generator_recorder.py
  generator_trace.py
  intermediates.py
  intermediates_creator.py
  loader_functions.py
)
source_group("scripts" FILES ${SCRIPTS_SRC})

file(GLOB_RECURSE MAKO_TEMPLATES "templates/*.mako")
source_group(mako FILES ${MAKO_TEMPLATES})

target_sources(LevelZero_codegen PRIVATE
  ${MAKO_TEMPLATES}
  ${SCRIPTS_SRC}
)

set(LEVEL_ZERO_INPUT_JSON ${LEVEL_ZERO_ROOT}/scripts/spec_metadata/input.json)
set(LEVEL_ZERO_INCLUDE_DIR ${LEVEL_ZERO_ROOT}/include)
set(LEVEL_ZERO_LOADER_HEADERS
  ${LEVEL_ZERO_INCLUDE_DIR}/loader/ze_loader.h
  ${LEVEL_ZERO_INCLUDE_DIR}/layers/zel_tracing_api.h
  ${LEVEL_ZERO_INCLUDE_DIR}/layers/zel_tracing_ddi.h
  ${LEVEL_ZERO_INCLUDE_DIR}/layers/zel_tracing_register_cb.h
)

set(LEVEL_ZERO_SCRIPTS_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(LEVEL_ZERO_SCRIPT_OUTPUT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(LEVEL_ZERO_GENERATED_FILES
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/common/dispatch/zeDispatchAuto.h
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/common/dispatch/zeDispatchAuto.cpp
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandIdsAuto.h
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/common/layer_interface/structuresAuto.h
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/common/layer_interface/structuresAuto.cpp
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandsAuto.h
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandIndexAuto.h
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandCodersAuto.h
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandCodersAuto.cpp
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandSerializersAuto.h
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandSerializersAuto.cpp
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/common/layer_interface/layerAuto.h
  ${CODER_TESTS}
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/recorder/encoderLayerAuto.h
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/recorder/encoderLayerAuto.cpp
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/recorder/recorderWrappersAuto.cpp
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/player/commandRunnersAuto.h
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/player/commandRunnersAuto.cpp
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/player/levelZeroCommandFactoryAuto.cpp
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/player/replayStructuresAuto.h
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/player/replayStructuresAuto.cpp
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/layers/trace/printEnumsAuto.h
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/layers/trace/printStructuresAuto.h
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/layers/trace/printStructuresAuto.cpp
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/layers/trace/traceLayerAuto.h
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/layers/trace/traceLayerAuto.cpp
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/interceptor/interceptorAuto.cpp
  ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR}/interceptor/interceptorAuto.def
)

add_custom_command(
  OUTPUT ${STAMP_FILE} ${LEVEL_ZERO_GENERATED_FILES}
  COMMAND ${CMAKE_COMMAND} -E echo "Running Level Zero code generation script..."
  COMMAND ${Python3_EXECUTABLE} ${LEVEL_ZERO_SCRIPTS_DIR}/generator.py
          --input-json ${LEVEL_ZERO_INPUT_JSON}
          --include-dir ${LEVEL_ZERO_INCLUDE_DIR}
          --output ${LEVEL_ZERO_SCRIPT_OUTPUT_DIR} ${CODER_TEST_ARGS}
  COMMAND ${CMAKE_COMMAND} -E touch ${STAMP_FILE}
  WORKING_DIRECTORY ${LEVEL_ZERO_SCRIPTS_DIR}
  DEPENDS ${SCRIPTS_SRC} ${MAKO_TEMPLATES} ${LEVEL_ZERO_INPUT_JSON} ${LEVEL_ZERO_LOADER_HEADERS}
          ${LEVEL_ZERO_SCRIPTS_DIR}/command_ids.json
)
