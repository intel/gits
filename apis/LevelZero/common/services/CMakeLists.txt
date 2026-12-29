# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

# The services the recorder and the player share: the loading of the plugins and the images
# created.
add_library(LevelZero_services STATIC
  imageService.h
  imageService.cpp
  pluginService.h
  pluginService.cpp
)

target_include_directories(LevelZero_services
  PUBLIC ${CMAKE_CURRENT_SOURCE_DIR} ${CMAKE_SOURCE_DIR}/plugins
)

target_link_libraries(LevelZero_services
  PUBLIC LevelZero_types
  PRIVATE common configuration log
)

set_target_properties(LevelZero_services PROPERTIES FOLDER LevelZero)