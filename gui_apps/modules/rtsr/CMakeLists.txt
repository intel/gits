# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(RTSR_MODULE_DIR ${CMAKE_CURRENT_SOURCE_DIR})

# Protocol, transport and state serialization, shared with this module's plugins.
add_subdirectory(shared)
add_subdirectory(toolchain)

list(APPEND RTSR_MODULE_HEADER
  ${RTSR_MODULE_DIR}/ui/rtsrPanel.h
  ${RTSR_MODULE_DIR}/ui/rtsrModule.h
  ${RTSR_MODULE_DIR}/ui/rtsrEvents.h
  ${RTSR_MODULE_DIR}/ui/rtsrLabels.h
  ${RTSR_MODULE_DIR}/ui/rtsrText.h
  ${RTSR_MODULE_DIR}/ui/rtsrRunContext.h
  ${RTSR_MODULE_DIR}/ui/rtsrShaderPanel.h
  ${RTSR_MODULE_DIR}/ui/rtsrShaderSourceCache.h
  ${RTSR_MODULE_DIR}/ui/rtsrShaderBatch.h
  ${RTSR_MODULE_DIR}/ui/rtsrShaderBatchJob.h
  ${RTSR_MODULE_DIR}/ui/rtsrShaderExportJob.h
  ${RTSR_MODULE_DIR}/ui/rtsrShaderFile.h
  ${RTSR_MODULE_DIR}/ui/rtsrShaderImport.h
  ${RTSR_MODULE_DIR}/ui/rtsrShaderImportJob.h
  ${RTSR_MODULE_DIR}/ui/rtsrReplacementService.h
  ${RTSR_MODULE_DIR}/ui/rtsrPerformancePanel.h
  ${RTSR_MODULE_DIR}/ui/rtsrPerformanceStats.h
  ${RTSR_MODULE_DIR}/ui/rtsrPlot.h
  ${RTSR_MODULE_DIR}/ui/rtsrSelection.h
)

list(APPEND RTSR_MODULE_SOURCE
  ${RTSR_MODULE_DIR}/ui/rtsrPanel.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrModule.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrText.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrRunContext.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrShaderPanel.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrShaderSourceCache.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrShaderBatch.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrShaderBatchJob.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrShaderExportJob.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrShaderFile.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrShaderImport.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrShaderImportJob.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrReplacementService.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrPerformancePanel.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrPerformanceStats.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrPlot.cpp
  ${RTSR_MODULE_DIR}/ui/rtsrSelection.cpp
)
source_group("UI/Source files" FILES ${RTSR_MODULE_SOURCE})
source_group("UI/Header files" FILES ${RTSR_MODULE_HEADER})

if(WIN64)
  add_library(rtsr_module SHARED ${RTSR_MODULE_HEADER} ${RTSR_MODULE_SOURCE})

  target_include_directories(rtsr_module
  PUBLIC
    ${VULKAN_HEADERS_DIR}
    ${IMGUI_COLOR_TEXT_EDIT_DIR}
    ${PLOG_SOURCE_DIR}/include
    ${COMMON_HEADER_DIR}
  PRIVATE
    # ImGuiFileDialog ships with imgui_addons but does not publish its include
    # directory; only the export dialog implementation needs it.
    ${IMGUI_FILE_DIALOG_DIR}
  )

  target_link_libraries(rtsr_module
  PUBLIC
    rtsr_module_shared
  PRIVATE
    rtsr_module_toolchain
    common
    # Only the performance view plots, and no public header of this module exposes
    # an ImPlot type, so it stays private to the implementation.
    implot
  )

  target_compile_options(rtsr_module PRIVATE
    $<$<OR:$<CXX_COMPILER_ID:GNU>,$<CXX_COMPILER_ID:Clang>>:
      -Wno-deprecated-enum-enum-conversion
      -Wno-error=reorder
      -Wno-error=sign-compare
      -Wno-error=parentheses
      -Wno-error=sequence-point
      -Wno-error=unknown-pragmas
    >
    $<$<CXX_COMPILER_ID:MSVC>:
      /wd4996  # deprecated warnings
      /wd4244  # conversion warnings
      /wd4267  # size_t conversion warnings
      /wd4018  # signed/unsigned mismatch
    >
  )

  add_dependencies(rtsr_module generate_font_header)

  # The toolchain's dxil-spirv comes as a DLL; no other binary imports it.
  gui_module(rtsr_module rtsr INSTALL DEPENDENCIES dxil-spirv-c-shared)
  set_target_properties(rtsr_module PROPERTIES FOLDER "${GUI_MODULES_FOLDER}/rtsr")
endif()

# GITS plugins shipped by this module. They are ordinary GITS plugins and install
# next to the others, into Plugins/<API>/<name>.
add_subdirectory(gitsPlugins/common)

if(BUILD_DIRECTX_PLUGINS)
  add_subdirectory(gitsPlugins/DirectX/rtsr)
endif()
if(WIN32 AND BUILD_VULKAN_PLUGINS)
  add_subdirectory(gitsPlugins/Vulkan/rtsr)
endif()
