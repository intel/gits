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
  ${CMAKE_CURRENT_SOURCE_DIR}/recorderWrappersAuto.cpp
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

# Linked into the GITS recorder library, which exports GITSRecorderOpenCL.
add_library(OpenCL_recorder STATIC
  ${GENERATED_SRC}
  include/applicationCallback.h
  include/captureManager.h
  include/handleArgumentUpdaters.h
  include/hostMemoryCheck.h
  include/hostPtrMemoryCapture.h
  include/hostPtrObjectService.h
  include/includeDirectories.h
  include/kernelArgKindService.h
  include/programBinaryCapture.h
  include/programBinaryService.h
  include/recorderInterface.h
  include/recorderWrappers.h
  include/unsupportedCommand.h
  include/usmCallReservations.h
  include/usmMemoryCapture.h
  include/usmMemoryService.h
  applicationCallback.cpp
  captureManager.cpp
  externalHandleCapture.cpp
  glObjectCapture.cpp
  hostMemoryCheck.cpp
  hostPtrMemoryCapture.cpp
  hostPtrObjectService.cpp
  kernelArgKindService.cpp
  programBinaryService.cpp
  recorder.cpp
  recorderWrappersCustom.cpp
  unsupportedCommand.cpp
  usmMemoryCapture.cpp
  usmMemoryService.cpp
)

add_dependencies(OpenCL_recorder OpenCL_codegen)

target_include_directories(OpenCL_recorder PUBLIC include)

target_link_libraries(OpenCL_recorder PRIVATE
  OpenCL_dispatch
  OpenCL_layer_interface
  OpenCL_memory_zeroing
  OpenCL_services
  OpenCL_trace
  OpenCL_types
  configuration
  log
  tbb
  xxhash
)

set_target_properties(OpenCL_recorder PROPERTIES FOLDER OpenCL)

# Checks what the recorder keeps about the objects of an application: reference counts,
# also from several threads, what kernel arguments take, the counts of written elements,
# the programs binaries came from, what the host wrote to host and shared memory of unified
# shared memory, what each call reserved of it, and the memory objects created with
# CL_MEM_USE_HOST_PTR. It needs no OpenCL driver and records no stream, so it compiles the
# sources it tests instead of linking the recorder. Run the executable; it prints failures and
# exits non-zero.
add_executable(OpenCL_recorder_services_test
  tests/recorderServicesTest.cpp
  hostPtrObjectService.cpp
  kernelArgKindService.cpp
  programBinaryService.cpp
  usmMemoryService.cpp
)
target_include_directories(OpenCL_recorder_services_test PRIVATE include)
target_link_libraries(OpenCL_recorder_services_test PRIVATE
  OpenCL_layer_interface
  OpenCL_services
  configuration
  tbb
  xxhash
)
set_target_properties(OpenCL_recorder_services_test PROPERTIES FOLDER OpenCL/OpenCL_tests)

# Calls the recorder's wrappers with fake functions of a driver and the trace on, without a
# stream, and checks that arguments the driver refuses reach it and that exported handles keep
# their owners apart from those of other APIs. Run the executable; it prints failures and exits
# non-zero, or ends as a failing application does.
add_executable(OpenCL_recorder_wrappers_test
  tests/recorderWrappersTest.cpp
)
target_link_libraries(OpenCL_recorder_wrappers_test PRIVATE
  OpenCL_recorder
  OpenCL_layer_interface
  OpenCL_dispatch
  OpenCL_services
  OpenCL_types
  common
  configuration
  tbb
)
add_custom_command(TARGET OpenCL_recorder_wrappers_test POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_RUNTIME_DLLS:OpenCL_recorder_wrappers_test>
    $<TARGET_FILE_DIR:OpenCL_recorder_wrappers_test>
  COMMAND_EXPAND_LISTS
)
set_target_properties(OpenCL_recorder_wrappers_test PROPERTIES FOLDER OpenCL/OpenCL_tests)

# Checks which objects get keys: the capture manager decides it from whether a stream is recorded
# and from the layers. It needs no OpenCL driver and records no stream; its capture manager has no
# layer. Run the executable; it prints failures and exits non-zero.
add_executable(OpenCL_recorder_keys_test
  tests/recorderKeysTest.cpp
)
target_link_libraries(OpenCL_recorder_keys_test PRIVATE
  OpenCL_recorder
  OpenCL_layer_interface
  OpenCL_dispatch
  OpenCL_services
  OpenCL_types
  common
  configuration
  tbb
)
add_custom_command(TARGET OpenCL_recorder_keys_test POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_RUNTIME_DLLS:OpenCL_recorder_keys_test>
    $<TARGET_FILE_DIR:OpenCL_recorder_keys_test>
  COMMAND_EXPAND_LISTS
)
set_target_properties(OpenCL_recorder_keys_test PROPERTIES FOLDER OpenCL/OpenCL_tests)

# Checks that a plugin does not wait in a callback of the application when no stream is
# recorded. It needs no OpenCL driver and loads no plugin. Run the executable; it prints
# failures and exits non-zero.
add_executable(OpenCL_recorder_callbacks_test
  tests/recorderCallbacksTest.cpp
)
target_link_libraries(OpenCL_recorder_callbacks_test PRIVATE
  OpenCL_recorder
  OpenCL_layer_interface
  OpenCL_dispatch
  OpenCL_services
  OpenCL_types
  common
  configuration
  tbb
)
add_custom_command(TARGET OpenCL_recorder_callbacks_test POST_BUILD
  COMMAND ${CMAKE_COMMAND} -E copy_if_different
    $<TARGET_RUNTIME_DLLS:OpenCL_recorder_callbacks_test>
    $<TARGET_FILE_DIR:OpenCL_recorder_callbacks_test>
  COMMAND_EXPAND_LISTS
)
set_target_properties(OpenCL_recorder_callbacks_test PROPERTIES FOLDER OpenCL/OpenCL_tests)
