# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(STAMP_FILE ${CMAKE_CURRENT_BINARY_DIR}/OpenCL_codegen.stamp)

if(WITH_TESTS)
  set(CODER_TESTS "${CMAKE_CURRENT_BINARY_DIR}/commandCodersTestAuto.cpp")
  set(CODER_TEST_ARGS --coder-tests "${CODER_TESTS}")
endif()
add_custom_target(OpenCL_codegen DEPENDS ${STAMP_FILE} ${CODER_TESTS})
set_target_properties(OpenCL_codegen PROPERTIES FOLDER OpenCL)

set(SCRIPTS_SRC
  command_exclusion.py
  command_ids.json
  command_ids.py
  command_routing.py
  command_support.py
  generator.py
  generator_cl_layer.py
  generator_dispatch.py
  generator_helpers.py
  generator_interceptor.py
  generator_layer_interface.py
  generator_player.py
  generator_recorder.py
  generator_subcapture.py
  generator_trace.py
  generator_types.py
  gl_object_metadata.py
  handle_metadata.py
  info_query_metadata.py
  intermediates.py
  intermediates_creator.py
  pointer_metadata.py
  trace_metadata.py
)
source_group("scripts" FILES ${SCRIPTS_SRC})

file(GLOB_RECURSE MAKO_TEMPLATES "templates/*.mako")
source_group(mako FILES ${MAKO_TEMPLATES})

# Registries of what cl.xml lacks, in its schema. The generator always merges
# supplementary_cl.xml and takes any further ones as arguments.
set(SUPPLEMENTARY_XML ${CMAKE_CURRENT_SOURCE_DIR}/supplementary_cl.xml)
set(SUPPLEMENTARY_XML_ARGS "")
source_group("registries" FILES ${SUPPLEMENTARY_XML})

target_sources(OpenCL_codegen PRIVATE
  ${MAKO_TEMPLATES}
  ${SCRIPTS_SRC}
  ${SUPPLEMENTARY_XML}
)

set(OPENCL_SCRIPTS_DIR ${CMAKE_CURRENT_SOURCE_DIR})
set(OPENCL_SCRIPT_OUTPUT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/..)
set(OPENCL_GENERATED_TYPES_FILES
  ${OPENCL_SCRIPT_OUTPUT_DIR}/common/types/clSupplementaryAuto.h
)
set(OPENCL_GENERATED_DISPATCH_FILES
  ${OPENCL_SCRIPT_OUTPUT_DIR}/common/dispatch/clDispatchAuto.h
  ${OPENCL_SCRIPT_OUTPUT_DIR}/common/dispatch/clDispatchAuto.cpp
)
set(OPENCL_GENERATED_LAYER_INTERFACE_FILES
  ${OPENCL_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandIdsAuto.h
  ${OPENCL_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandIndexAuto.h
  ${OPENCL_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandsAuto.h
  ${OPENCL_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandCodersAuto.h
  ${OPENCL_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandCodersAuto.cpp
  ${OPENCL_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandSerializersAuto.h
  ${OPENCL_SCRIPT_OUTPUT_DIR}/common/layer_interface/commandSerializersAuto.cpp
  ${OPENCL_SCRIPT_OUTPUT_DIR}/common/layer_interface/handleTypeIndexAuto.h
  ${OPENCL_SCRIPT_OUTPUT_DIR}/common/layer_interface/layerAuto.h
  ${CODER_TESTS}
)
set(OPENCL_GENERATED_RECORDER_FILES
  ${OPENCL_SCRIPT_OUTPUT_DIR}/recorder/encoderLayerAuto.h
  ${OPENCL_SCRIPT_OUTPUT_DIR}/recorder/encoderLayerAuto.cpp
  ${OPENCL_SCRIPT_OUTPUT_DIR}/recorder/recorderWrappersAuto.cpp
)
set(OPENCL_GENERATED_TRACE_FILES
  ${OPENCL_SCRIPT_OUTPUT_DIR}/layers/trace/printEnumsAuto.h
  ${OPENCL_SCRIPT_OUTPUT_DIR}/layers/trace/traceLayerAuto.h
  ${OPENCL_SCRIPT_OUTPUT_DIR}/layers/trace/traceLayerAuto.cpp
)
set(OPENCL_GENERATED_PLAYER_FILES
  ${OPENCL_SCRIPT_OUTPUT_DIR}/player/commandRunnersAuto.h
  ${OPENCL_SCRIPT_OUTPUT_DIR}/player/commandRunnersAuto.cpp
  ${OPENCL_SCRIPT_OUTPUT_DIR}/player/openCLCommandFactoryAuto.cpp
)
set(OPENCL_GENERATED_SUBCAPTURE_FILES
  ${OPENCL_SCRIPT_OUTPUT_DIR}/subcapture/objectVisitorAuto.cpp
)
set(OPENCL_GENERATED_INTERCEPTOR_FILES
  ${OPENCL_SCRIPT_OUTPUT_DIR}/interceptor/interceptorAuto.cpp
  ${OPENCL_SCRIPT_OUTPUT_DIR}/interceptor/interceptorAuto.def
)
set(OPENCL_GENERATED_LAYER_FILES
  ${OPENCL_SCRIPT_OUTPUT_DIR}/layer/layerDispatchAuto.h
  ${OPENCL_SCRIPT_OUTPUT_DIR}/layer/layerAuto.def
)

add_custom_command(
  OUTPUT ${STAMP_FILE} ${OPENCL_GENERATED_TYPES_FILES} ${OPENCL_GENERATED_DISPATCH_FILES}
         ${OPENCL_GENERATED_LAYER_INTERFACE_FILES} ${OPENCL_GENERATED_RECORDER_FILES}
         ${OPENCL_GENERATED_TRACE_FILES} ${OPENCL_GENERATED_PLAYER_FILES}
         ${OPENCL_GENERATED_SUBCAPTURE_FILES} ${OPENCL_GENERATED_INTERCEPTOR_FILES} ${OPENCL_GENERATED_LAYER_FILES}
  COMMAND ${CMAKE_COMMAND} -E echo "Running OpenCL code generation script..."
  COMMAND ${Python3_EXECUTABLE} ${OPENCL_SCRIPTS_DIR}/generator.py
          --xml ${CL_XML_PATH} ${SUPPLEMENTARY_XML_ARGS}
          --output ${OPENCL_SCRIPT_OUTPUT_DIR} ${CODER_TEST_ARGS}
  COMMAND ${CMAKE_COMMAND} -E touch ${STAMP_FILE}
  WORKING_DIRECTORY ${OPENCL_SCRIPTS_DIR}
  DEPENDS ${SCRIPTS_SRC} ${MAKO_TEMPLATES} ${CL_XML_PATH} ${SUPPLEMENTARY_XML}
)

unset(OpenCL_codegen CACHE)
