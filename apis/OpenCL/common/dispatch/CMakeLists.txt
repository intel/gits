# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/clDispatchAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/clDispatchAuto.cpp
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

# Embed the object in each owner's binary alongside its dispatch::GetRealFunction.
add_library(OpenCL_dispatch OBJECT
  ${GENERATED_SRC}
  clDispatchCustom.cpp
  driverRouting.h
  driverRouting.cpp
  extensionFunctions.h
  extensionFunctions.cpp
  imageQuery.h
  makePluginDriver.h
  programBinaryQuery.h
  realFunctions.h
)
add_dependencies(OpenCL_dispatch OpenCL_codegen)
target_include_directories(OpenCL_dispatch PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(OpenCL_dispatch PUBLIC OpenCL_types PRIVATE log)
set_target_properties(OpenCL_dispatch PROPERTIES FOLDER OpenCL/OpenCL_common)
