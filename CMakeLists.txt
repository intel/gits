# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

cmake_minimum_required(VERSION 3.13)
project(gits)

set(WIN64 FALSE)
if (WIN32)
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(WIN64 TRUE)
  elseif("${CMAKE_GENERATOR}" MATCHES "(Win64|IA64)")
    set(WIN64 TRUE)
  elseif("${CMAKE_GENERATOR_PLATFORM}" MATCHES "x64")
    set(WIN64 TRUE)
  endif()
endif()

if(DEFINED ENV{VIRTUAL_ENV})
  message("Python venv detected: $ENV{VIRTUAL_ENV}")
  set(Python3_FIND_VIRTUALENV FIRST)
endif()

find_package(Python3 3.10 REQUIRED COMPONENTS Interpreter)
list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")
include(gits_version)

set_property(GLOBAL PROPERTY USE_FOLDERS ON)
# Solution folder grouping the GUI applications (launcher, studio).
set(GUI_APPS_FOLDER "gui_apps")
set(CMAKE_SKIP_INSTALL_ALL_DEPENDENCY TRUE)
# Static and object libraries don't link, so let them compile without waiting for the libraries
# they link to. Dependencies on code generation and custom commands are kept (CMake 3.19+).
set(CMAKE_OPTIMIZE_DEPENDENCIES ON)

# build options
option(WITH_TESTS "Build and register GITS tests" OFF)
option(WITH_VULKAN "Build Vulkan component" ON)
if(WITH_VULKAN)
  add_definitions(-DWITH_VULKAN)
endif()

# Register the Vulkan GITS recorder layer with the OS at install time. It is an
# explicit layer, so it doesn't record until a user explicitly enables it.
option(REGISTER_VULKAN_LAYER "Register the Vulkan GITS recorder layer at install time" ON)

set(GITS_SKIP_INSTALL_PATH_DEFAULT OFF)
option(SKIP_INSTALL_PATH "Leave installation path placeholders in staged configs" ${GITS_SKIP_INSTALL_PATH_DEFAULT})

# Experimental, work-in-progress new OpenGL backend (see apis/OpenGL/). Built by
# default on Windows x64 and x86-64 Linux, the platforms it can be tested on.
# ARCH, not CMAKE_SIZEOF_VOID_P, tells a 32-bit Linux build on a 64-bit host.
if(WIN64 OR (UNIX AND CMAKE_SYSTEM_PROCESSOR MATCHES "^(x86_64|AMD64|amd64)$" AND
             NOT "${ARCH}" STREQUAL "-m32"))
  option(WITH_OPENGL "Build the experimental OpenGL backend" ON)
else()
  option(WITH_OPENGL "Build the experimental OpenGL backend" OFF)
endif()
if(WITH_OPENGL)
  add_definitions(-DWITH_OPENGL)
endif()

# Work-in-progress OpenCL backend (see apis/OpenCL/). Built by default on
# Windows x64, the only platform it supports so far.
if(WIN64)
  option(WITH_OPENCL "Build the OpenCL backend" ON)
else()
  option(WITH_OPENCL "Build the OpenCL backend" OFF)
endif()
if(WITH_OPENCL)
  add_definitions(-DWITH_OPENCL)
endif()

# Work-in-progress Level Zero backend (see apis/LevelZero/). Built by default on
# Windows x64, the only platform it supports so far.
if(WIN64)
  option(WITH_LEVELZERO "Build the Level Zero backend" ON)
else()
  option(WITH_LEVELZERO "Build the Level Zero backend" OFF)
endif()
if(WITH_LEVELZERO)
  add_definitions(-DWITH_LEVELZERO)
endif()

option(SKIP_THIRDPARTY_FETCH "Skip fetching third-party dependencies" OFF)
if(SKIP_THIRDPARTY_FETCH)
  add_definitions(-DSKIP_THIRDPARTY_FETCH)
endif()

if(WIN64)
option(WITH_GUI "Build GUI Apps" ON)
else()
option(WITH_GUI "Build GUI Apps" OFF)
endif()

if(WITH_GUI)
  add_definitions(-DWITH_GUI)
endif()

if(WIN64)
  # DIRECTX enabled only on Windows x64
  option(WITH_DIRECTX "Build DIRECTX component" ON)
else()
  option(WITH_DIRECTX "Build DIRECTX component" OFF)
endif()
if(WITH_DIRECTX)
  add_definitions(-DWITH_DIRECTX)
endif()

option(OFFLINE_MODE "Offline mode" OFF)
if(OFFLINE_MODE)
  add_definitions(-DOFFLINE_MODE)
  message("Offline Mode: no download of third party libraries, assuming folders are prepopulated.")
endif()


execute_process(COMMAND ${Python3_EXECUTABLE} -c "import mako" RESULT_VARIABLE MAKO_IMPORT OUTPUT_QUIET ERROR_QUIET)
if(NOT MAKO_IMPORT EQUAL 0)
  message(FATAL_ERROR "Mako templates not installed. GITS requires Mako to generate files. Use 'pip install Mako' to install.")
endif()
execute_process(COMMAND ${Python3_EXECUTABLE} -c "import requests" RESULT_VARIABLE REQUESTS_IMPORT OUTPUT_QUIET ERROR_QUIET)
if(NOT REQUESTS_IMPORT EQUAL 0)
  message(FATAL_ERROR "requests not installed. GITS requires requests to install dependencies. Use 'pip install requests' to install.")
endif()
execute_process(COMMAND ${Python3_EXECUTABLE} -c "import retrying" RESULT_VARIABLE RETRYING_IMPORT OUTPUT_QUIET ERROR_QUIET)
if(NOT RETRYING_IMPORT EQUAL 0)
  message(FATAL_ERROR "retrying not installed. GITS requires retrying to install dependencies. Use 'pip install retrying' to install.")
endif()
execute_process(COMMAND ${Python3_EXECUTABLE} -c "import yaml" RESULT_VARIABLE YAML_IMPORT OUTPUT_QUIET ERROR_QUIET)
if(NOT YAML_IMPORT EQUAL 0)
  message(FATAL_ERROR "PyYAML not installed. GITS requires PyYAML to generate files. Use 'pip install -r requirements.txt' to install all required packages.")
endif()
if (WITH_DIRECTX)
  execute_process(COMMAND ${Python3_EXECUTABLE} -c "import cxxheaderparser" RESULT_VARIABLE CXXHEADERPARSER_IMPORT OUTPUT_QUIET ERROR_QUIET)
  if(NOT CXXHEADERPARSER_IMPORT EQUAL 0)
    message(FATAL_ERROR "cxxheaderparser not installed. GITS requires cxxheaderparser to generate files. Use 'pip install cxxheaderparser' to install.")
  endif()
endif()

set(WIN64 FALSE)
if (WIN32)
  if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(WIN64 TRUE)
  elseif("${CMAKE_GENERATOR}" MATCHES "(Win64|IA64)")
    set(WIN64 TRUE)
  elseif("${CMAKE_GENERATOR_PLATFORM}" MATCHES "x64")
    set(WIN64 TRUE)
  endif()
endif()

if(WIN32)
  if (WITH_DIRECTX)
    set(DIRECTX_INSTALL_SUBDIR "FilesToCopyDirectX" CACHE INTERNAL "")
  endif()
  set(Vulkan_INSTALL_SUBDIR "FilesToCopyVulkan" CACHE INTERNAL "")
  set(VulkanLayer_INSTALL_SUBDIR "VulkanLayer" CACHE INTERNAL "")
  set(OpenGL_INSTALL_SUBDIR "FilesToCopyOGL" CACHE INTERNAL "")
  set(OpenCL_INSTALL_SUBDIR "FilesToCopyOCL" CACHE INTERNAL "")
  set(OpenCLLayer_INSTALL_SUBDIR "OpenCLLayer" CACHE INTERNAL "")
  set(LevelZero_INSTALL_SUBDIR "FilesToCopyL0" CACHE INTERNAL "")
elseif(UNIX)
  set(Vulkan_INSTALL_SUBDIR "Vulkan" CACHE INTERNAL "")
  set(VulkanLayer_INSTALL_SUBDIR "VulkanLayer" CACHE INTERNAL "")
  set(OpenGL_INSTALL_SUBDIR "OpenGL" CACHE INTERNAL "")
  set(OpenCL_INSTALL_SUBDIR "OpenCL" CACHE INTERNAL "")
  set(OpenCLLayer_INSTALL_SUBDIR "OpenCLLayer" CACHE INTERNAL "")
  set(LevelZero_INSTALL_SUBDIR "LevelZero" CACHE INTERNAL "")
else()
  set(Vulkan_INSTALL_SUBDIR "." CACHE INTERNAL "")
  set(VulkanLayer_INSTALL_SUBDIR "." CACHE INTERNAL "")
  set(OpenGL_INSTALL_SUBDIR "." CACHE INTERNAL "")
  set(OpenCL_INSTALL_SUBDIR "." CACHE INTERNAL "")
  set(OpenCLLayer_INSTALL_SUBDIR "." CACHE INTERNAL "")
  set(LevelZero_INSTALL_SUBDIR "." CACHE INTERNAL "")
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

set(CMAKE_CXX_FLAGS_DEBUG "${CMAKE_CXX_FLAGS_DEBUG} -D_DEBUG")

if(UNIX AND NOT ARCH STREQUAL "-march=armv8-a")
  add_definitions(-msse4.2)
endif()

if(NOT MSVC)
  add_definitions(-Wall -Wno-unused-function -Wno-system-headers -Wno-write-strings -Wno-format -fno-strict-aliasing -fPIC -Doverride= "${ARCH}")
endif()

include(custom_functions)

if(UNIX)
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wno-overloaded-virtual -Wno-unused-variable -Wno-conversion-null -Wno-pointer-arith -Wno-switch -Wno-deprecated-declarations -Werror")
elseif(MSVC)
  add_definitions(-D_CRT_SECURE_NO_WARNINGS -DWIN32_LEAN_AND_MEAN -DNOMINMAX -D_SILENCE_CXX17_SHARED_PTR_UNIQUE_DEPRECATION_WARNING)
  add_compile_options(/MP /W3 /wd4005 /wd4065 /wd4100 /wd4480 /wd4481 /wd4482 /wd4503 /wd4505 /wd4611 /wd4702 /wd4800 /wd4244 /wd4267 /wd4312 /bigobj)
  add_compile_options("/MT$<$<CONFIG:Debug>:d>")
  add_compile_options("$<$<NOT:$<CONFIG:Debug>>:/GS->")
  add_link_options(/DYNAMICBASE:NO /LARGEADDRESSAWARE /FIXED:NO)
  add_link_options("$<$<NOT:$<CONFIG:DEBUG>>:/OPT:REF>")
endif()

if(UNIX)
  add_link_options("LINKER:--no-undefined" "LINKER:--as-needed")
endif()

if(NOT MSVC)
  add_definitions(-fvisibility=hidden)
endif()

include(thirdparty_system)
if(WITH_TESTS)
  include(import_catch2)
endif()
include(import_xxhash)
if (MSVC)
  include(import_stackwalker)
endif()
include(import_glregistry)
if(WITH_OPENCL)
  include(import_cldocs)
  include(import_clheaders)
endif()
if(WITH_LEVELZERO)
  include(import_level_zero)
endif()
if(WITH_DIRECTX)
  include(import_detours)
  include(import_directxtex)
  include(import_xess)
  include(import_d3dext_sdk)
  include(import_agilitysdk)
  include(import_dxc)
  include(import_directml)
  include(import_directstorage)
  include(import_nvapi)
endif()
include(import_stb)
include(import_fastio)
include(import_json)
include(import_asio)
include(import_cereal)
if(WITH_GUI)
  include(import_dxil_spirv)
  include(import_glslang)
endif()
include(import_yamlcpp)
include(import_lz4)
include(import_zstd)
include(import_argshxx)
include(import_imgui)
include(import_intel_one_mono)
include(import_material_design_icons)
include(import_icon_font_cpp_headers)
include(import_plog)
include(import_imguicolortextedit)
include(import_imguifiledialog)
include(import_implot)
include(import_vulkan_headers)
if(NOT "${ARCH}" STREQUAL "-m32")
  include(import_tbb)
endif()
install_and_setup_thirdparty()

if(WIN32)
  set(PLTFRM "win32")
else()
  if("${ARCH}" STREQUAL "-m32")
    set(PLTFRM "lnx_32")
  elseif("${ARCH}" STREQUAL "-m64")
    set(PLTFRM "lnx_64")
  else()
    set(PLTFRM "lnx_arm")
  endif()
endif()
set(PLATFORM ${PLTFRM} CACHE INTERNAL "Platform string")

add_subdirectory(common)
# OpenGL comes before Vulkan because its targets have the most compile work, and parallel builds
# start targets roughly in the order their directories are added.
if(WITH_OPENGL)
  if(NOT CMAKE_SIZEOF_VOID_P EQUAL 8 OR "${ARCH}" STREQUAL "-m32")
    message(FATAL_ERROR "WITH_OPENGL is currently 64-bit-only.")
  endif()
  add_subdirectory(apis/OpenGL)
endif()
if(WITH_VULKAN)
  add_subdirectory(apis/Vulkan)
endif()
if(WITH_OPENCL)
  if(NOT WIN64)
    message(FATAL_ERROR "WITH_OPENCL is currently Windows x64 only.")
  endif()
  add_subdirectory(apis/OpenCL)
endif()
if(WITH_LEVELZERO)
  if(NOT WIN64)
    message(FATAL_ERROR "WITH_LEVELZERO is currently Windows x64 only.")
  endif()
  add_subdirectory(apis/LevelZero)
endif()
add_subdirectory(playerLib)
add_subdirectory(player)
add_subdirectory(recorder)
if(WITH_DIRECTX)
  add_subdirectory(apis/DirectX)
endif()
if(WITH_VULKAN)
  set(BUILD_VULKAN_PLUGINS ON)
endif()
if(WITH_DIRECTX)
  set(BUILD_DIRECTX_PLUGINS ON)
endif()
if(WITH_OPENGL)
  set(BUILD_OPENGL_PLUGINS ON)
endif()
if(WITH_OPENCL)
  set(BUILD_OPENCL_PLUGINS ON)
endif()
if(WITH_LEVELZERO)
  set(BUILD_LEVELZERO_PLUGINS ON)
endif()
if(WITH_VULKAN OR WITH_DIRECTX OR WITH_OPENGL OR WITH_OPENCL OR WITH_LEVELZERO)
  add_subdirectory(plugins ${CMAKE_BINARY_DIR}/plugins)
endif()
if(WITH_GUI)
  add_subdirectory(gui_apps)
  message("Enabling GUI Apps")
endif()
if(WITH_TESTS)
  enable_testing()
  add_subdirectory(tests)
endif()

if(ARCH AND NOT MSVC)
  set_target_properties(gits_player PROPERTIES LINK_FLAGS "${ARCH}")
  set_target_properties(gits_recorder PROPERTIES LINK_FLAGS "${ARCH}")
endif()
if(WITH_VULKAN AND NOT MSVC)
  set_target_properties(Vulkan_interceptor PROPERTIES LINK_FLAGS "${ARCH}")
  set_target_properties(Vulkan_layer PROPERTIES LINK_FLAGS "${ARCH}")
endif()

# Aggregate target for all code generation
add_custom_target(all_codegen)
set_target_properties(all_codegen PROPERTIES FOLDER "codegen")
add_dependencies(all_codegen config_codegen generate_font_header)
if(WITH_VULKAN)
  add_dependencies(all_codegen Vulkan_codegen)
endif()
if(WITH_DIRECTX)
  add_dependencies(all_codegen DirectX_codegen)
endif()
if(WITH_OPENGL)
  add_dependencies(all_codegen OpenGL_codegen)
endif()
if(WITH_OPENCL)
  add_dependencies(all_codegen OpenCL_codegen)
endif()
if(WITH_LEVELZERO)
  add_dependencies(all_codegen LevelZero_codegen)
endif()

install(DIRECTORY docs/ DESTINATION Documentation
  PATTERN "AGENTS.install.md" EXCLUDE
)

add_custom_target(serveDocs
    COMMAND ${CMAKE_COMMAND} -E env PYTHONUTF8=1 PYTHONIOENCODING=utf-8
        "${Python3_EXECUTABLE}" -u "${CMAKE_SOURCE_DIR}/Scripts/docs/serve_mkdocs.py"
    WORKING_DIRECTORY ${CMAKE_SOURCE_DIR}
    COMMENT "Starting documentation server..."
    USES_TERMINAL
    VERBATIM
)
if(CMAKE_GENERATOR MATCHES "Visual Studio")
  # MSBuild otherwise decodes custom command output using the OEM code page.
  file(GENERATE OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/serveDocs.props" CONTENT [=[
<Project>
  <ItemDefinitionGroup>
    <CustomBuild>
      <StdOutEncoding>UTF-8</StdOutEncoding>
      <StdErrEncoding>UTF-8</StdErrEncoding>
    </CustomBuild>
  </ItemDefinitionGroup>
</Project>
]=])
  set_property(TARGET serveDocs PROPERTY VS_USER_PROPS
    "${CMAKE_CURRENT_BINARY_DIR}/serveDocs.props")
endif()


if(WIN32)
  if(WITH_VULKAN AND NOT SKIP_INSTALL_PATH)
    if("${CMAKE_GENERATOR_PLATFORM}" MATCHES "Win32")
	  set(PLATFORM Win32)
	else()
	  set(PLATFORM x64)
	endif()
    if(REGISTER_VULKAN_LAYER)
      set(INSTALL_GITS_VK_LAYER ${CMAKE_CURRENT_SOURCE_DIR}/Scripts/Installer/install_vulkan_layer.bat)
      set(LAYER_DLL_PATH "Recorder\\\\${VulkanLayer_INSTALL_SUBDIR}")
      install(CODE "execute_process(COMMAND cmd /c \"${INSTALL_GITS_VK_LAYER}\" \"${PLATFORM}\" \"\${CMAKE_INSTALL_PREFIX}\\\\${LAYER_DLL_PATH}\\\\\")")
    endif()
  endif()
endif()

set(GITS_CONFIG "gits_config.yml")
set(CONFIG_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/Config")

set(CONFIG_DEFAULT_OUTPUT "${CONFIG_OUTPUT}/${GITS_CONFIG}")

if(WIN32)
  set(PLATFORM "win32")
else()
  if("${ARCH}" STREQUAL "-m32")
    set(PLATFORM "lnx_32")
  elseif("${ARCH}" STREQUAL "-m64")
    set(PLATFORM "lnx_64")
  else()
    set(PLATFORM "lnx_arm")
  endif()
endif()

if(SKIP_INSTALL_PATH)
install(CODE "execute_process(COMMAND \"${Python3_EXECUTABLE}\" \"${CONFIG_GENERATOR}\" --platform ${PLATFORM} --installpath \"skip\" \
  --step DefaultConfiguration --configYML \"${METAFILE_CONFIG}\" --enumYML \"${METAFILE_ENUM}\" --outDir \"${CONFIG_OUTPUT}\")")
else()
install(CODE "execute_process(COMMAND \"${Python3_EXECUTABLE}\" \"${CONFIG_GENERATOR}\" --platform ${PLATFORM} --installpath \"\${CMAKE_INSTALL_PREFIX}\" \
  --step DefaultConfiguration --configYML \"${METAFILE_CONFIG}\" --enumYML \"${METAFILE_ENUM}\" --outDir \"${CONFIG_OUTPUT}\")")
endif(SKIP_INSTALL_PATH)

if(WITH_OPENGL)
  install(FILES ${CONFIG_DEFAULT_OUTPUT} DESTINATION Recorder/${OpenGL_INSTALL_SUBDIR})
endif()
if(WITH_VULKAN)
  install(FILES ${CONFIG_DEFAULT_OUTPUT} DESTINATION Recorder/${VulkanLayer_INSTALL_SUBDIR})
  install(FILES ${CONFIG_DEFAULT_OUTPUT} DESTINATION Recorder/${Vulkan_INSTALL_SUBDIR})
endif()
if(WITH_DIRECTX)
  install(FILES ${CONFIG_DEFAULT_OUTPUT} DESTINATION Recorder/${DIRECTX_INSTALL_SUBDIR})
endif()
if(WITH_OPENCL)
  install(FILES ${CONFIG_DEFAULT_OUTPUT} DESTINATION Recorder/${OpenCL_INSTALL_SUBDIR})
  install(FILES ${CONFIG_DEFAULT_OUTPUT} DESTINATION Recorder/${OpenCLLayer_INSTALL_SUBDIR})
endif()
if(WITH_LEVELZERO)
  install(FILES ${CONFIG_DEFAULT_OUTPUT} DESTINATION Recorder/${LevelZero_INSTALL_SUBDIR})
endif()

install(FILES ${CONFIG_DEFAULT_OUTPUT} DESTINATION Player)

# CCode is only for DirectX for now
if(WITH_DIRECTX)
  include(ccode_install)
endif()

function(get_all_targets_recursive targets_var dir)
  get_property(targets DIRECTORY ${dir} PROPERTY BUILDSYSTEM_TARGETS)
  get_property(subdirs DIRECTORY ${dir} PROPERTY SUBDIRECTORIES)

  foreach(subdir IN LISTS subdirs)
      get_all_targets_recursive(subdir_targets ${subdir})
      list(APPEND targets ${subdir_targets})
  endforeach()

  set(${targets_var} ${targets} PARENT_SCOPE)
endfunction()

if(WIN32)
  # Get all targets and install their PDB files
  get_all_targets_recursive(all_targets ${CMAKE_CURRENT_SOURCE_DIR})
  
  foreach(target IN LISTS all_targets)
    get_target_property(target_type ${target} TYPE)
    if(target_type MATCHES "EXECUTABLE|SHARED_LIBRARY")
        install(FILES $<TARGET_PDB_FILE:${target}>
            DESTINATION debug_symbols/${target}
            COMPONENT debug_symbols
            EXCLUDE_FROM_ALL
            OPTIONAL
        )
    endif()
  endforeach()
endif()
