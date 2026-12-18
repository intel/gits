# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

add_library(Vulkan_recorder STATIC)

set(ROOT_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/captureManager.h
  ${CMAKE_CURRENT_SOURCE_DIR}/captureManager.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/captureLayerManager.h
  ${CMAKE_CURRENT_SOURCE_DIR}/captureLayerManager.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/dispatchTableCache.h
  ${CMAKE_CURRENT_SOURCE_DIR}/../common/utils/vulkanHelpers.h
)
source_group("" FILES ${ROOT_SRC})

set(CAPTURE_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/vulkanRecorderInterface.h
  ${CMAKE_CURRENT_SOURCE_DIR}/vulkanRecorder.h
  ${CMAKE_CURRENT_SOURCE_DIR}/vulkanRecorder.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/wrappersAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/wrappersAuto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/encoderLayerAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/encoderLayerAuto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/capabilitySuppressionLayer.h
  ${CMAKE_CURRENT_SOURCE_DIR}/capabilitySuppressionLayer.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/captureCustomizationLayer.h
  ${CMAKE_CURRENT_SOURCE_DIR}/captureCustomizationLayer.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/captureCustomizationLayerGroup.h
  ${CMAKE_CURRENT_SOURCE_DIR}/captureCustomizationLayerGroup.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/descriptorCaptureLayer.h
  ${CMAKE_CURRENT_SOURCE_DIR}/descriptorCaptureLayer.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/descriptorUpdateTemplateCaptureLayer.h
  ${CMAKE_CURRENT_SOURCE_DIR}/descriptorUpdateTemplateCaptureLayer.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/memoryMappingCaptureLayer.h
  ${CMAKE_CURRENT_SOURCE_DIR}/memoryMappingCaptureLayer.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/memoryRequirementsCaptureLayer.h
  ${CMAKE_CURRENT_SOURCE_DIR}/memoryRequirementsCaptureLayer.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/rayTracingCaptureLayer.h
  ${CMAKE_CURRENT_SOURCE_DIR}/rayTracingCaptureLayer.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/windowCaptureLayer.h
  ${CMAKE_CURRENT_SOURCE_DIR}/windowCaptureLayer.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/handleArgumentUpdaters.h
  ${CMAKE_CURRENT_SOURCE_DIR}/handleArgumentUpdatersAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/handleArgumentUpdatersAuto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/handleArgumentUpdatersCustom.h
  ${CMAKE_CURRENT_SOURCE_DIR}/handleArgumentUpdatersCustom.cpp
)
source_group("capture" FILES ${CAPTURE_SRC})

set(SERVICES_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/mapTrackingService.h
  ${CMAKE_CURRENT_SOURCE_DIR}/mapTrackingService.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/windowTrackingService.h
  ${CMAKE_CURRENT_SOURCE_DIR}/windowTrackingService.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/descriptorUpdateTemplateService.h
  ${CMAKE_CURRENT_SOURCE_DIR}/descriptorUpdateTemplateService.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/pNextChainCopy.h
  ${CMAKE_CURRENT_SOURCE_DIR}/pNextChainCopy.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/rayTracingCaptureService.h
  ${CMAKE_CURRENT_SOURCE_DIR}/rayTracingCaptureService.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/descriptorBufferCaptureService.h
  ${CMAKE_CURRENT_SOURCE_DIR}/descriptorBufferCaptureService.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/descriptorHeapCaptureService.h
  ${CMAKE_CURRENT_SOURCE_DIR}/descriptorHeapCaptureService.cpp
)
source_group("services" FILES ${SERVICES_SRC})

set(ALL_SRC
  ${ROOT_SRC}
  ${CAPTURE_SRC}
  ${SERVICES_SRC}
)

set_auto_generated_property(FILE_LIST ${ALL_SRC})

target_sources(Vulkan_recorder PRIVATE
  ${ALL_SRC}
)

target_link_libraries(Vulkan_recorder PRIVATE
  stream
  gits_recorder_interface
  Vulkan_layer_interface
  Vulkan_services
  Vulkan_trace
  Vulkan_resource_dumping
  Vulkan_coders
  Vulkan_utils
  Vulkan_api_debug
  tbb
)

target_link_libraries(Vulkan_recorder PRIVATE
  Vulkan_hud
)


set_target_properties(Vulkan_recorder PROPERTIES FOLDER Vulkan)

# Host-only test of the per-thread dispatch table cache: no GPU, no driver, no stream. Run the
# executable; it prints failures and exits non-zero.
add_executable(Vulkan_dispatch_table_cache_test
  ${CMAKE_CURRENT_SOURCE_DIR}/tests/dispatchTableCacheTest.cpp
)

target_include_directories(Vulkan_dispatch_table_cache_test PRIVATE ${CMAKE_CURRENT_SOURCE_DIR})

if(UNIX)
  target_link_libraries(Vulkan_dispatch_table_cache_test PRIVATE pthread)
endif()

set_target_properties(Vulkan_dispatch_table_cache_test PROPERTIES FOLDER Vulkan)
