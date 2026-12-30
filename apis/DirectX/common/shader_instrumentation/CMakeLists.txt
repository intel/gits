# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

add_library(DirectX_shader_instrumentation STATIC)
set(SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR})

set(SHADER_INSTRUMENTATION_FILES
  ${SRC_DIR}/pipelineStateInstrumentation.h
  ${SRC_DIR}/pipelineStateInstrumentation.cpp
  ${SRC_DIR}/stateObjectInstrumentation.h
  ${SRC_DIR}/stateObjectInstrumentation.cpp
  ${SRC_DIR}/shaderAccessInstrumentation.h
  ${SRC_DIR}/shaderAccessInstrumentation.cpp
  ${SRC_DIR}/shaderAccessPacking.h
  ${SRC_DIR}/shaderAccessPacking.cpp
  ${SRC_DIR}/dxbcShaderConversion.h
  ${SRC_DIR}/dxbcShaderConversion.cpp
  ${SRC_DIR}/shaderAccessesReadback.h
  ${SRC_DIR}/rootArguments.h
  ${SRC_DIR}/rootArguments.cpp
  ${SRC_DIR}/shaderReflection.h
  ${SRC_DIR}/shaderReflection.cpp
)
source_group("" FILES ${SHADER_INSTRUMENTATION_FILES})

set_auto_generated_property(FILE_LIST ${SHADER_INSTRUMENTATION_FILES})

target_sources(DirectX_shader_instrumentation PRIVATE
  ${SHADER_INSTRUMENTATION_FILES}
)

target_include_directories(DirectX_shader_instrumentation PUBLIC
  ${SRC_DIR}
)

target_link_libraries(DirectX_shader_instrumentation PRIVATE
  DirectX_layer_interface
  DirectX_utils
  dxcompiler.lib
)

target_link_libraries(DirectX_shader_instrumentation INTERFACE delayimp.lib)
target_link_options(DirectX_shader_instrumentation INTERFACE "/DELAYLOAD:dxcompiler.dll")

set_target_properties(DirectX_shader_instrumentation PROPERTIES LINKER_LANGUAGE CXX)
set_target_properties(DirectX_shader_instrumentation PROPERTIES FOLDER DirectX/DirectX_common)
