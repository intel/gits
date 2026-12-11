# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

add_library(DirectX_resource_dumping STATIC)
set(SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR})

set(ROOT_SRC
  ${SRC_DIR}/resourceDumpingLayerGroup.h
  ${SRC_DIR}/resourceDumpingLayerGroup.cpp
)
source_group("" FILES ${ROOT_SRC})

set(SCREENSHOTS_SRC
  ${SRC_DIR}/screenshotsLayer.h
  ${SRC_DIR}/screenshotsLayer.cpp
  ${SRC_DIR}/screenshotDump.h
  ${SRC_DIR}/screenshotDump.cpp
)
source_group("screenshots" FILES ${SCREENSHOTS_SRC})

set(RESOURCE_DUMP_SRC
  ${SRC_DIR}/resourceDumpLayerAuto.h
  ${SRC_DIR}/resourceDumpLayerAuto.cpp
  ${SRC_DIR}/resourceDumpLayerCustom.cpp
  ${SRC_DIR}/resourceDumpService.h
  ${SRC_DIR}/resourceDumpService.cpp
)
source_group("resource_dump" FILES ${RESOURCE_DUMP_SRC})

set(RENDER_TARGETS_DUMP_SRC
  ${SRC_DIR}/renderTargetsDumpLayer.h
  ${SRC_DIR}/renderTargetsDumpLayer.cpp
  ${SRC_DIR}/renderTargetsDump.h
  ${SRC_DIR}/renderTargetsDump.cpp
)
source_group("render_targets_dump" FILES ${RENDER_TARGETS_DUMP_SRC})

set(DISPATCH_OUTPUT_DUMP_SRC
  ${SRC_DIR}/dispatchOutputsDumpLayer.h
  ${SRC_DIR}/dispatchOutputsDumpLayer.cpp
  ${SRC_DIR}/dispatchOutputsDump.h
  ${SRC_DIR}/dispatchOutputsDump.cpp
  ${SRC_DIR}/dispatchOutputsDumpService.h
  ${SRC_DIR}/dispatchOutputsDumpService.cpp
  ${SRC_DIR}/dispatchOutputsAnalyzer.h
  ${SRC_DIR}/dispatchOutputsAnalyzer.cpp
)
source_group("dispatch_outputs_dump" FILES ${DISPATCH_OUTPUT_DUMP_SRC})

set(ACCELERATION_STRUCTURES_DUMP_SRC
  ${SRC_DIR}/accelerationStructuresDumpLayer.h
  ${SRC_DIR}/accelerationStructuresDumpLayer.cpp
  ${SRC_DIR}/accelerationStructuresDump.h
  ${SRC_DIR}/accelerationStructuresDump.cpp
)
source_group("acceleration_structures_dump" FILES ${ACCELERATION_STRUCTURES_DUMP_SRC})

set(ROOT_SIGNATURE_DUMP_SRC
  ${SRC_DIR}/rootSignatureDump.h
  ${SRC_DIR}/rootSignatureDump.cpp
  ${SRC_DIR}/rootSignatureDumpLayer.h
  ${SRC_DIR}/rootSignatureDumpLayer.cpp
)
source_group("root_signature_dump" FILES ${ROOT_SIGNATURE_DUMP_SRC})

set(PIPELINE_STATE_DUMP_SRC
  ${SRC_DIR}/pipelineStateDumpLayer.h
  ${SRC_DIR}/pipelineStateDumpLayer.cpp
  ${SRC_DIR}/graphicsPipelineState.h
  ${SRC_DIR}/graphicsPipelineState.cpp
  ${SRC_DIR}/computePipelineState.h
  ${SRC_DIR}/computePipelineState.cpp
  ${SRC_DIR}/pipelineBindingState.h
  ${SRC_DIR}/pipelineBindingState.cpp
  ${SRC_DIR}/pipelineStateExecuteIndirectDump.h
  ${SRC_DIR}/pipelineStateExecuteIndirectDump.cpp
  ${SRC_DIR}/pipelineStateDispatchRaysDump.h
  ${SRC_DIR}/pipelineStateDispatchRaysDump.cpp
  ${SRC_DIR}/pipelineStateBufferReadback.h
  ${SRC_DIR}/pipelineStateBufferReadback.cpp
  ${SRC_DIR}/pipelineStateInstrumentation.h
  ${SRC_DIR}/pipelineStateInstrumentation.cpp
  ${SRC_DIR}/pipelineStateInstrumentationLayer.h
  ${SRC_DIR}/pipelineStateInstrumentationLayer.cpp
  ${SRC_DIR}/stateObjectInstrumentation.h
  ${SRC_DIR}/stateObjectInstrumentation.cpp
  ${SRC_DIR}/pipelineStateStreamDescDump.h
  ${SRC_DIR}/pipelineStateStreamDescDump.cpp
  ${SRC_DIR}/stateObjectTracker.h
  ${SRC_DIR}/stateObjectTracker.cpp
  ${SRC_DIR}/stateObjectDump.h
  ${SRC_DIR}/stateObjectDump.cpp
  ${SRC_DIR}/shaderDisassembler.h
  ${SRC_DIR}/shaderDisassembler.cpp
  ${SRC_DIR}/shaderReflection.h
  ${SRC_DIR}/shaderReflection.cpp
  ${SRC_DIR}/shaderAccessInstrumentation.h
  ${SRC_DIR}/shaderAccessInstrumentation.cpp
  ${SRC_DIR}/shaderDump.h
  ${SRC_DIR}/shaderDump.cpp
)
source_group("pipeline_state_dump" FILES ${PIPELINE_STATE_DUMP_SRC})

set(ALL_SRC
  ${ROOT_SRC}
  ${SCREENSHOTS_SRC}
  ${RESOURCE_DUMP_SRC}
  ${RENDER_TARGETS_DUMP_SRC}
  ${DISPATCH_OUTPUT_DUMP_SRC}
  ${ACCELERATION_STRUCTURES_DUMP_SRC}
  ${ROOT_SIGNATURE_DUMP_SRC}
  ${PIPELINE_STATE_DUMP_SRC}
)

set_auto_generated_property(FILE_LIST  ${ALL_SRC})

target_sources(DirectX_resource_dumping PRIVATE
  ${ALL_SRC}
)

target_include_directories(DirectX_resource_dumping PRIVATE
  ${CMAKE_SOURCE_DIR}/third_party/DirectXTex/DirectXTex
)

target_link_libraries(DirectX_resource_dumping PRIVATE
  DirectX_layer_interface
  DirectX_utils
  dxcompiler.lib
  d3dcompiler.lib
)

target_link_libraries(DirectX_resource_dumping INTERFACE delayimp.lib)
target_link_options(DirectX_resource_dumping INTERFACE "/DELAYLOAD:dxcompiler.dll")

set_target_properties(DirectX_resource_dumping PROPERTIES FOLDER DirectX/DirectX_layers)
