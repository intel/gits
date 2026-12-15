# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/commandRunnersAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/commandRunnersAuto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/openCLCommandFactoryAuto.cpp
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

# Linked into the GITS player library, which gives it the OpenCL commands of a stream.
add_library(OpenCL_player STATIC
  ${GENERATED_SRC}
  include/blockingCallReturnedRunner.h
  include/blockingCallService.h
  include/bufferContentsRunner.h
  include/commandRunnerBase.h
  include/hostMemoryService.h
  include/logClErrorLayer.h
  include/openCLCommandFactory.h
  include/platformChoice.h
  include/platformSelection.h
  include/playerLayerManager.h
  include/playerManager.h
  include/programSubstitutionLayer.h
  include/queryText.h
  include/replayArguments.h
  include/skippedCommand.h
  include/unsupportedCommandRunner.h
  include/usmMemoryUpdateRunner.h
  blockingCallReturnedRunner.cpp
  blockingCallService.cpp
  bufferContentsRunner.cpp
  commandRunnerBase.cpp
  commandRunnersCustom.cpp
  hostMemoryService.cpp
  logClErrorLayer.cpp
  platformSelection.cpp
  playerLayerManager.cpp
  playerManager.cpp
  programSubstitutionLayer.cpp
  replayArguments.cpp
  skippedCommand.cpp
  unsupportedCommandRunner.cpp
  usmMemoryUpdateRunner.cpp
)

add_dependencies(OpenCL_player OpenCL_codegen)

target_include_directories(OpenCL_player
  PUBLIC include
  PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}
)

target_link_libraries(OpenCL_player
  PUBLIC OpenCL_layer_interface
  PRIVATE OpenCL_dispatch OpenCL_memory_zeroing OpenCL_services OpenCL_subcapture OpenCL_trace
          common configuration log
)

set_target_properties(OpenCL_player PROPERTIES FOLDER OpenCL)

# Checks when the player launches the blocking calls whose launch the runners deferred, and
# whether blocking. It needs no OpenCL driver, so it compiles the service instead of linking
# the player. Run the executable; it prints failures and exits non-zero.
add_executable(OpenCL_blocking_call_service_test
  tests/blockingCallServiceTest.cpp
  blockingCallService.cpp
)
target_include_directories(OpenCL_blocking_call_service_test PRIVATE include)
target_link_libraries(OpenCL_blocking_call_service_test PRIVATE
  OpenCL_layer_interface
  OpenCL_dispatch
  OpenCL_services
  log
)
set_target_properties(OpenCL_blocking_call_service_test PROPERTIES FOLDER OpenCL/OpenCL_tests)

# Checks when the player frees the memory of the commands of a queue, without an OpenCL driver.
add_executable(OpenCL_host_memory_service_test
  tests/hostMemoryServiceTest.cpp
  hostMemoryService.cpp
)
target_include_directories(OpenCL_host_memory_service_test PRIVATE include)
target_link_libraries(OpenCL_host_memory_service_test PRIVATE
  OpenCL_layer_interface
  OpenCL_dispatch
  OpenCL_services
  log
)
set_target_properties(OpenCL_host_memory_service_test PROPERTIES FOLDER OpenCL/OpenCL_tests)

# Checks which values of kernel arguments the player translates the addresses in, and when it
# stops at a partition of a device into sub-devices, without an OpenCL driver.
add_executable(OpenCL_replay_arguments_test
  tests/replayArgumentsTest.cpp
)
target_include_directories(OpenCL_replay_arguments_test PRIVATE include)
target_link_libraries(OpenCL_replay_arguments_test PRIVATE
  OpenCL_layer_interface
  OpenCL_services
  log
)
set_target_properties(OpenCL_replay_arguments_test PROPERTIES FOLDER OpenCL/OpenCL_tests)

# Checks which platform of the replay each platform of a stream is replayed on without
# OpenCL.Player.PlatformOverride, without an OpenCL driver.
add_executable(OpenCL_platform_choice_test
  tests/platformChoiceTest.cpp
)
target_include_directories(OpenCL_platform_choice_test PRIVATE include)
target_link_libraries(OpenCL_platform_choice_test PRIVATE OpenCL_layer_interface)
set_target_properties(OpenCL_platform_choice_test PROPERTIES FOLDER OpenCL/OpenCL_tests)

# Checks what the player gives the driver with OpenCL.Player.ProgramSubstitution, and when it
# stops, without an OpenCL driver.
add_executable(OpenCL_program_substitution_test
  tests/programSubstitutionLayerTest.cpp
  programSubstitutionLayer.cpp
)
target_include_directories(OpenCL_program_substitution_test PRIVATE include)
target_link_libraries(OpenCL_program_substitution_test PRIVATE
  OpenCL_layer_interface
  log
)
set_target_properties(OpenCL_program_substitution_test PROPERTIES FOLDER OpenCL/OpenCL_tests)

# Checks what the player enqueues in the place of a command a layer skipped, without an OpenCL
# driver.
add_executable(OpenCL_skipped_command_test
  tests/skippedCommandTest.cpp
  skippedCommand.cpp
)
target_include_directories(OpenCL_skipped_command_test PRIVATE include)
target_link_libraries(OpenCL_skipped_command_test PRIVATE
  OpenCL_layer_interface
  OpenCL_dispatch
)
set_target_properties(OpenCL_skipped_command_test PROPERTIES FOLDER OpenCL/OpenCL_tests)
