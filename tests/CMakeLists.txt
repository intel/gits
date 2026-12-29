# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

add_subdirectory("${CATCH2_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/third_party/Catch2" EXCLUDE_FROM_ALL)
include("${CATCH2_SOURCE_DIR}/extras/Catch.cmake")

add_custom_target(gits_tests)
set_target_properties(gits_tests PROPERTIES FOLDER Tests)

function(gits_add_tests target label)
  add_executable(${target} ${ARGN})
  target_link_libraries(${target} PRIVATE Catch2::Catch2WithMain)
  set_target_properties(${target} PROPERTIES FOLDER "Tests/${label}")
  add_dependencies(gits_tests ${target})
  catch_discover_tests(${target}
    TEST_PREFIX "${target}."
    DISCOVERY_MODE PRE_TEST
    PROPERTIES LABELS "${label}"
  )
endfunction()

function(gits_add_python_tests name label directory)
  add_test(NAME ${name}
    COMMAND "${Python3_EXECUTABLE}" -m unittest discover -s "${CMAKE_CURRENT_SOURCE_DIR}/${directory}"
  )
  set_tests_properties(${name} PROPERTIES LABELS "${label};codegen")
endfunction()

add_subdirectory(common)
if(WITH_OPENGL)
  add_subdirectory(apis/OpenGL)
  gits_add_python_tests(OpenGL_codegen_tests OpenGL apis/OpenGL/codegen)
endif()
if(WITH_VULKAN)
  add_subdirectory(apis/Vulkan)
endif()
if(WITH_OPENCL)
  add_subdirectory(apis/OpenCL)
  gits_add_python_tests(OpenCL_codegen_tests OpenCL apis/OpenCL/codegen)
endif()
if(WITH_LEVELZERO)
  add_subdirectory(apis/LevelZero)
  gits_add_python_tests(LevelZero_codegen_tests LevelZero apis/LevelZero/codegen)
endif()
add_subdirectory(plugins)
