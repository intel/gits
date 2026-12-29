# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

gits_add_tests(Vulkan_coders_tests Vulkan
  coders/coderRoundTripTest.cpp
)
target_link_libraries(Vulkan_coders_tests PRIVATE Vulkan_coders Vulkan_layer_interface)

gits_add_tests(Vulkan_recorder_tests Vulkan
  recorder/dispatchTableCacheTest.cpp
)
target_include_directories(Vulkan_recorder_tests PRIVATE ${CMAKE_SOURCE_DIR}/apis/Vulkan/recorder)
if(UNIX)
  target_link_libraries(Vulkan_recorder_tests PRIVATE pthread)
endif()

gits_add_tests(Vulkan_resource_dumping_tests Vulkan
  resourceDumping/resourcesDumpTest.cpp
)
target_link_libraries(Vulkan_resource_dumping_tests PRIVATE
  Vulkan_resource_dumping
  Vulkan_layer_interface
  Vulkan_utils
)
target_include_directories(Vulkan_resource_dumping_tests PRIVATE ${STB_DIR})

gits_add_tests(Vulkan_subcapture_tests Vulkan
  subcapture/chainReductionTest.cpp
  subcapture/externalOwnershipTest.cpp
)
target_link_libraries(Vulkan_subcapture_tests PRIVATE Vulkan_subcapture Vulkan_layer_interface)

