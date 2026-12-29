# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

gits_add_tests(OpenGL_recorder_tests OpenGL
  recorder/pageRunsTest.cpp
)
target_include_directories(OpenGL_recorder_tests PRIVATE
  ${CMAKE_SOURCE_DIR}/apis/OpenGL/recorder/include
)

if(WIN32)
  target_sources(OpenGL_recorder_tests PRIVATE
    recorder/watchedShadowTest.cpp
    ${CMAKE_SOURCE_DIR}/apis/OpenGL/recorder/watchedShadow.cpp
  )
  target_link_libraries(OpenGL_recorder_tests PRIVATE log)
endif()
