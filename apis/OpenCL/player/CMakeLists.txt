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
