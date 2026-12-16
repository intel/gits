# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/encoderLayerAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/encoderLayerAuto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/clientArraysLayerAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/clientArraysLayerAuto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/recorderWrappers0Auto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/recorderWrappers1Auto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/recorderWrappers2Auto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/recorderWrappers3Auto.cpp
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

add_library(OpenGL_recorder STATIC
  ${GENERATED_SRC}
  include/bufferShadowService.h
  include/capabilitySuppressionService.h
  include/captureCustomizationLayer.h
  include/captureLayerManager.h
  include/captureManager.h
  include/clientArraysService.h
  include/clientMemoryCapture.h
  include/currentContext.h
  include/glBufferQueries.h
  include/glContextCapabilities.h
  include/glxDrawableIdentityService.h
  include/handleArgumentUpdaters.h
  include/mapTrackingService.h
  include/mapTrackingWrappers.h
  include/mappedTextureLayer.h
  include/mappedTextureService.h
  include/pixelFormatCaptureLayer.h
  include/realDriver.h
  include/recorderInterface.h
  include/recorderScreenshotsLayer.h
  include/recursionGuard.h
  include/recorderWrappers.h
  include/uniformArrayCaptureLayer.h
  include/unsupportedCommand.h
  include/watchedShadow.h
  include/windowGeometryTrackingLayer.h
  include/windowGeometryTrackingService.h
  bufferShadowService.cpp
  capabilitySuppressionService.cpp
  captureCustomizationLayer.cpp
  captureLayerManager.cpp
  captureManager.cpp
  clientArraysService.cpp
  clientMemoryCapture.cpp
  glBufferQueries.cpp
  glContextCapabilities.cpp
  glxDrawableIdentityService.cpp
  mapTrackingService.cpp
  mapTrackingWrappers.cpp
  mappedTextureLayer.cpp
  mappedTextureService.cpp
  pixelFormatCaptureLayer.cpp
  realDriver.cpp
  recorder.cpp
  recorderScreenshotsLayer.cpp
  recursionGuard.cpp
  uniformArrayCaptureLayer.cpp
  unsupportedCommand.cpp
  watchedShadow.cpp
  windowGeometryTrackingLayer.cpp
  windowGeometryTrackingService.cpp
)

add_dependencies(OpenGL_recorder OpenGL_codegen)

target_include_directories(OpenGL_recorder PUBLIC include)

target_link_libraries(OpenGL_recorder
  PUBLIC OpenGL_layer_interface
  # common_interface: messageBus.h, for clientArraysService.cpp's program-exit statistics.
  # xxhash: mappedTextureService.cpp hashes mapped texture contents to skip unchanged ones.
  # OpenGL_resource_dumping: the screenshot readback and image writing shared with the player.
  PRIVATE OpenGL_dispatch OpenGL_services OpenGL_resource_dumping OpenGL_platform OpenGL_utils
          common_interface log tbb xxhash
)
if(WIN32)
  # gdi32: PixelFormatCaptureLayer calls the real GetPixelFormat()/DescribePixelFormat() GDI
  # exports directly (see pixelFormatCaptureLayer.cpp) - mirrors OpenGL_player's identical
  # gdi32 dependency for HdcVirtualizationService's own ChoosePixelFormat/SetPixelFormat/
  # GetPixelFormat calls (player/CMakeLists.txt).
  # user32: windowGeometryTrackingService.cpp calls the real WindowFromDC()/GetClientRect()/
  # GetWindowRect()/IsWindowVisible() User32 exports directly - declared explicitly rather
  # than relying on some other dependency injecting it implicitly, mirroring
  # common/windowing/CMakeLists.txt's own explicit `user32` link on Win32.
  target_link_libraries(OpenGL_recorder PRIVATE gdi32 user32)
else()
  # windowGeometryTrackingService.cpp and glxDrawableIdentityService.cpp query GLX drawables and
  # X servers through the application's X connections.
  target_link_libraries(OpenGL_recorder PRIVATE xcb X11-xcb)
endif()

set_target_properties(OpenGL_recorder PROPERTIES FOLDER OpenGL)

# Host-only gate for the runs of written pages that coherent maps publish: no GPU, no driver, no
# stream. Run the executable; it prints failures and exits non-zero. It needs only the inline
# PageRuns() of watchedShadow.h, so it links nothing.
add_executable(OpenGL_recorder_page_runs_test
  ${CMAKE_CURRENT_SOURCE_DIR}/tests/pageRunsTest.cpp
)
target_include_directories(OpenGL_recorder_page_runs_test PRIVATE
  ${CMAKE_CURRENT_SOURCE_DIR}/include
)

set_target_properties(OpenGL_recorder_page_runs_test PROPERTIES FOLDER OpenGL/OpenGL_tests)

if(WIN32)
  # Host-only gate for the page-protected shadows of persistent maps, run like the one above.
  add_executable(OpenGL_recorder_watched_shadow_test
    ${CMAKE_CURRENT_SOURCE_DIR}/tests/watchedShadowTest.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/watchedShadow.cpp
  )
  target_include_directories(OpenGL_recorder_watched_shadow_test PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
  )
  target_link_libraries(OpenGL_recorder_watched_shadow_test PRIVATE log)
  set_target_properties(OpenGL_recorder_watched_shadow_test PROPERTIES FOLDER OpenGL/OpenGL_tests)
endif()