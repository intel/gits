# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

add_library(DirectX_dstorage_interception STATIC)
set(SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR})

set(ROOT_SRC
  ${SRC_DIR}/dstorageInterception.h
  ${SRC_DIR}/dstorageInterception.cpp
)
source_group("" FILES ${ROOT_SRC})

target_sources(DirectX_dstorage_interception PRIVATE
  ${ROOT_SRC}
)

target_include_directories(DirectX_dstorage_interception
PUBLIC
  ${SRC_DIR}
PRIVATE
  ${DIRECTX_DIR}/recorder
)

target_link_libraries(DirectX_dstorage_interception PRIVATE
  detours
  DirectX_layer_interface
)

set_target_properties(DirectX_dstorage_interception PROPERTIES FOLDER DirectX/DirectX_interceptors)
