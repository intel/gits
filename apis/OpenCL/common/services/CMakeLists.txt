# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The services the recorder and the player share: the mapping between the handles of the
# objects of the application and their keys in a stream, the references the application
# holds to them, and the shared virtual memory it allocated.
add_library(OpenCL_services STATIC
  handleMapService.h
  handleMapService.cpp
  pluginService.h
  pluginService.cpp
  referenceCountService.h
  referenceCountService.cpp
  svmService.h
  svmService.cpp
)

add_dependencies(OpenCL_services OpenCL_codegen)

target_include_directories(OpenCL_services
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/plugins
)

target_link_libraries(OpenCL_services
  PUBLIC OpenCL_layer_interface
  PRIVATE common configuration log
)

set_target_properties(OpenCL_services PROPERTIES FOLDER OpenCL/OpenCL_common)
