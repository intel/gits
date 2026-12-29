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
  ${CMAKE_CURRENT_SOURCE_DIR}/levelZeroCommandFactoryAuto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/replayStructuresAuto.h
  ${CMAKE_CURRENT_SOURCE_DIR}/replayStructuresAuto.cpp
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

# Linked into the GITS player library, which gives it the Level Zero commands of a stream.
add_library(LevelZero_player STATIC
  ${GENERATED_SRC}
  include/allocationMapService.h
  include/argumentResolver.h
  include/blockingCallReturnedRunner.h
  include/blockingCallService.h
  include/commandIdMapService.h
  include/commandRunnerBase.h
  include/handleMapService.h
  include/ipcHandleMapService.h
  include/levelZeroCommandFactory.h
  include/logZeErrorLayer.h
  include/memoryUpdateRunner.h
  include/playerManager.h
  include/replayArgumentResolver.h
  include/replayArguments.h
  include/unsupportedCommandRunner.h
  allocationMapService.cpp
  blockingCallReturnedRunner.cpp
  blockingCallService.cpp
  commandIdMapService.cpp
  commandRunnerBase.cpp
  handleMapService.cpp
  ipcHandleMapService.cpp
  logZeErrorLayer.cpp
  memoryUpdateRunner.cpp
  playerManager.cpp
  replayArgumentResolver.cpp
  replayArguments.cpp
  unsupportedCommandRunner.cpp
)

add_dependencies(LevelZero_player LevelZero_codegen)

target_include_directories(LevelZero_player PUBLIC include ${CMAKE_CURRENT_SOURCE_DIR})

target_link_libraries(LevelZero_player
  PUBLIC LevelZero_layer_interface LevelZero_services
  PRIVATE LevelZero_dispatch LevelZero_subcapture LevelZero_trace common configuration log
)

set_target_properties(LevelZero_player PROPERTIES FOLDER LevelZero)

# Checks that the structures a stream holds come back as the driver takes them, and that the
# memory of a stream maps to the replay. It needs no Level Zero driver. Run the executable; it
# prints failures and exits non-zero.
add_executable(LevelZero_player_test
  tests/replayArgumentsTest.cpp
)
target_link_libraries(LevelZero_player_test PRIVATE LevelZero_player LevelZero_dispatch configuration)
set_target_properties(LevelZero_player_test PROPERTIES FOLDER LevelZero)
