# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

set(GENERATED_SRC
  ${CMAKE_CURRENT_SOURCE_DIR}/interceptorAuto.cpp
  ${CMAKE_CURRENT_SOURCE_DIR}/interceptorAuto.def
)
set_source_files_properties(${GENERATED_SRC} PROPERTIES GENERATED TRUE)
source_group("Generated Files" FILES ${GENERATED_SRC})

# The version of the loader in third_party/dependencies.yaml, whose headers the exports
# are generated from: the version in the branch of its entry.
set(DEPENDENCIES_FILE ${CMAKE_SOURCE_DIR}/third_party/dependencies.yaml)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${DEPENDENCIES_FILE})
file(STRINGS ${DEPENDENCIES_FILE} DEPENDENCY_LINES)
set(IN_LEVEL_ZERO_ENTRY FALSE)
foreach(DEPENDENCY_LINE IN LISTS DEPENDENCY_LINES)
  if(DEPENDENCY_LINE MATCHES "^ *- name: level-zero$")
    set(IN_LEVEL_ZERO_ENTRY TRUE)
  elseif(IN_LEVEL_ZERO_ENTRY AND DEPENDENCY_LINE MATCHES "^ *- name:")
    break()
  elseif(IN_LEVEL_ZERO_ENTRY AND
         DEPENDENCY_LINE MATCHES "branch: v([0-9]+)\\.([0-9]+)\\.([0-9]+)")
    set(LEVEL_ZERO_LOADER_VERSION_MAJOR ${CMAKE_MATCH_1})
    set(LEVEL_ZERO_LOADER_VERSION_MINOR ${CMAKE_MATCH_2})
    set(LEVEL_ZERO_LOADER_VERSION_PATCH ${CMAKE_MATCH_3})
    break()
  endif()
endforeach()
if(NOT DEFINED LEVEL_ZERO_LOADER_VERSION_MAJOR)
  message(FATAL_ERROR
    "No branch of the form vMAJOR.MINOR.PATCH for level-zero in ${DEPENDENCIES_FILE}")
endif()
string(JOIN . LEVEL_ZERO_LOADER_VERSION ${LEVEL_ZERO_LOADER_VERSION_MAJOR}
  ${LEVEL_ZERO_LOADER_VERSION_MINOR} ${LEVEL_ZERO_LOADER_VERSION_PATCH})
set(VERSION_RESOURCE ${CMAKE_CURRENT_BINARY_DIR}/interceptorVersion.rc)
configure_file(interceptorVersion.rc.in ${VERSION_RESOURCE} @ONLY)

set(HAND_WRITTEN_SRC
  ../common/types/zeTypes.h
  ../recorder/include/recorderLoader.h
  interceptorExports.h
  interceptorCustom.h
  interceptorCustom.cpp
  interceptorVersion.rc.in
)

# The loader of the GITS recorder library, compiled into each library that loads it.
set(COMMON_SRC
  ${CMAKE_SOURCE_DIR}/common/legacy/exception.cpp
  ${CMAKE_SOURCE_DIR}/common/legacy/dynamic_linker.cpp
  ${CMAKE_SOURCE_DIR}/common/legacy/gitsLoader.cpp
  ${CMAKE_SOURCE_DIR}/common/legacy/tools_windows.cpp
)
source_group("common" FILES ${COMMON_SRC})

add_library(LevelZero_interceptor SHARED
  ${GENERATED_SRC}
  ${HAND_WRITTEN_SRC}
  ${COMMON_SRC}
  ${VERSION_RESOURCE}
)

add_dependencies(LevelZero_interceptor LevelZero_codegen)

target_include_directories(LevelZero_interceptor PRIVATE ../recorder/include)

target_link_libraries(LevelZero_interceptor PRIVATE
  LevelZero_types
  common_interface
  gits_recorder_interface
  log
)

# The library stands in for the real Level Zero loader, so it carries its name.
set_target_properties(LevelZero_interceptor PROPERTIES
  OUTPUT_NAME ze_loader
  FOLDER LevelZero
)

if(MSVC)
  install(FILES $<TARGET_PDB_FILE:LevelZero_interceptor>
    DESTINATION Recorder/${LevelZero_INSTALL_SUBDIR} OPTIONAL)
endif()

install(TARGETS LevelZero_interceptor
  RUNTIME DESTINATION Recorder/${LevelZero_INSTALL_SUBDIR}
  LIBRARY DESTINATION Recorder/${LevelZero_INSTALL_SUBDIR})
