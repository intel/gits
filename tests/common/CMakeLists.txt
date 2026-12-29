# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

gits_add_tests(common_tests common
  legacy/messageBusTest.cpp
  stream/crossApiObjectsTest.cpp
  stream/removedApisTest.cpp
  stream/restoredContentsTest.cpp
  stream/streamReaderTest.cpp
  stream/subcaptureAnalysisTest.cpp
)
target_link_libraries(common_tests PRIVATE common stream)

if(TARGET tbb)
  target_sources(common_tests PRIVATE stream/orderingRecorderTest.cpp)
  target_link_libraries(common_tests PRIVATE tbb)
  if(WIN32)
    add_custom_command(TARGET common_tests POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_if_different
        $<TARGET_RUNTIME_DLLS:common_tests> $<TARGET_FILE_DIR:common_tests>
      COMMAND_EXPAND_LISTS
    )
  endif()
endif()
