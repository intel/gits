# ===================== begin_copyright_notice ============================
#
# Copyright (C) 2023-2026 Intel Corporation
#
# SPDX-License-Identifier: MIT
#
# ===================== end_copyright_notice ==============================

add_library(DirectX_player STATIC)
set(SRC_DIR ${CMAKE_CURRENT_SOURCE_DIR})

set(ROOT_SRC
  ${SRC_DIR}/playerManager.h
  ${SRC_DIR}/playerManager.cpp
  ${SRC_DIR}/playerLayerManager.h
  ${SRC_DIR}/playerLayerManager.cpp
)
source_group("" FILES ${ROOT_SRC})

set(PLAYER_SRC
  ${SRC_DIR}/replayCustomizationLayer.h
  ${SRC_DIR}/replayCustomizationLayer.cpp
  ${SRC_DIR}/multithreadedShaderCompilationResolveLayer.h
  ${SRC_DIR}/multithreadedShaderCompilationResolveLayer.cpp
  ${SRC_DIR}/multithreadedShaderCompilationScheduleLayer.h
  ${SRC_DIR}/multithreadedShaderCompilationScheduleLayer.cpp
  ${SRC_DIR}/multithreadedShaderCompilationService.h
  ${SRC_DIR}/multithreadedShaderCompilationService.cpp
  ${SRC_DIR}/dllOverrideUseLayer.h
  ${SRC_DIR}/dllOverrideUseLayer.cpp
  ${SRC_DIR}/interfaceArgumentUpdaters.h
  ${SRC_DIR}/interfaceArgumentUpdaters.cpp
  ${SRC_DIR}/intelExtensions.h
)
source_group("player" FILES ${PLAYER_SRC})

set(SERVICES_SRC
  ${SRC_DIR}/windowService.h
  ${SRC_DIR}/windowService.cpp
  ${SRC_DIR}/playerGpuAddressService.h
  ${SRC_DIR}/playerGpuAddressService.cpp
  ${SRC_DIR}/replayDescriptorHandleService.h
  ${SRC_DIR}/replayDescriptorHandleService.cpp
  ${SRC_DIR}/mapTrackingService.h
  ${SRC_DIR}/mapTrackingService.cpp
  ${SRC_DIR}/heapAllocationService.h
  ${SRC_DIR}/heapAllocationService.cpp
  ${SRC_DIR}/adapterService.h
  ${SRC_DIR}/adapterService.cpp
  ${SRC_DIR}/intelExtensionsService.h
  ${SRC_DIR}/intelExtensionsService.cpp  
  ${SRC_DIR}/pipelineLibraryService.h
  ${SRC_DIR}/pipelineLibraryService.cpp
  ${SRC_DIR}/xessDispatchTableAuto.h
  ${SRC_DIR}/xellDispatchTableAuto.h
  ${SRC_DIR}/xefgDispatchTableAuto.h
  ${SRC_DIR}/xessService.h
  ${SRC_DIR}/xessService.cpp
  ${SRC_DIR}/contextMapService.h
)
source_group("services" FILES ${SERVICES_SRC})

set(RUNNER_SRC
  ${SRC_DIR}/commandRunnersCustom.h
  ${SRC_DIR}/commandRunnersCustom.cpp
  ${SRC_DIR}/commandRunnersAuto.h
  ${SRC_DIR}/commandRunnersAuto.cpp
  ${SRC_DIR}/directXCommandFactory.h
  ${SRC_DIR}/directXCommandFactoryAuto.cpp
)
source_group("runner" FILES ${RUNNER_SRC})

set(GPU_PATCH_SRC
  ${SRC_DIR}/gpuPatchLayer.h
  ${SRC_DIR}/gpuPatchLayer.cpp
  ${SRC_DIR}/raytracingShaderPatchService.h
  ${SRC_DIR}/raytracingShaderPatchService.cpp
  ${SRC_DIR}/gpuPatchCommandListService.h
  ${SRC_DIR}/gpuPatchCommandListService.cpp
  ${SRC_DIR}/gpuPatchLocalRootSignatureService.h
  ${SRC_DIR}/gpuPatchLocalRootSignatureService.cpp
  ${SRC_DIR}/raytracingResourceDump.h
  ${SRC_DIR}/raytracingResourceDump.cpp
  ${SRC_DIR}/gpuPatchDumpService.h
  ${SRC_DIR}/gpuPatchDumpService.cpp
  ${SRC_DIR}/executeIndirectDump.h
  ${SRC_DIR}/executeIndirectDump.cpp
  ${SRC_DIR}/executeIndirectShaderPatchService.h
  ${SRC_DIR}/executeIndirectShaderPatchService.cpp
)
source_group("gpu_patch" FILES ${GPU_PATCH_SRC})

set(DSTORAGE_SRC
  ${SRC_DIR}/dstorage/directStorageLayer.h
  ${SRC_DIR}/dstorage/directStorageLayer.cpp
)
source_group("dstorage" FILES ${DSTORAGE_SRC})

set(ALL_SRC
  ${ROOT_SRC}
  ${PLAYER_SRC}
  ${SERVICES_SRC}
  ${RUNNER_SRC}
  ${GPU_PATCH_SRC}
  ${DSTORAGE_SRC}
)

set_auto_generated_property(FILE_LIST ${ALL_SRC})

target_sources(DirectX_player PRIVATE
  ${ALL_SRC}
)

target_include_directories(DirectX_player PRIVATE
  ${DIRECTX_DIR}/layers/trace
  ${DIRECTX_DIR}/layers/subcapture
  ${DIRECTX_DIR}/layers/execution_serialization
  ${DIRECTX_DIR}/layers/frame_loop
  ${DIRECTX_DIR}/layers/command_list_split
  ${DIRECTX_DIR}/layers/api_debug
  ${DIRECTX_DIR}/layers/resource_dumping
  ${DIRECTX_DIR}/layers/skip_calls
  ${DIRECTX_DIR}/layers/portability
  ${DIRECTX_DIR}/layers/address_pinning
  ${DIRECTX_DIR}/layers/ccode
  ${DIRECTX_DIR}/recorder
  ${CMAKE_SOURCE_DIR}/third_party/DirectXTex/DirectXTex
  ${PLUGINS_DIR}
  ${SRC_DIR}
)

target_link_libraries(DirectX_player PRIVATE
  stream
  windowing
  DirectX_layer_interface
  DirectX_api_debug
  DirectX_trace
  DirectX_resource_dumping
  DirectX_subcapture
  DirectX_execution_serialization
  DirectX_frame_loop
  DirectX_command_list_split
  DirectX_coders
  DirectX_imgui_hud
  DirectX_utils
  DirectX_skip_calls
  DirectX_portability
  DirectX_address_pinning
  DirectX_ccode
  ${INTEL_EXT_DIR}/lib/x64/Release/igdext64.lib
  ${NVAPI_DIR}/amd64/nvapi64.lib
)

set_target_properties(DirectX_player PROPERTIES FOLDER DirectX)

set(D3D12_RUNTIME_FILES
  ${AGILITY_SDK_DIR}/bin/x64/D3D12Core.dll
  ${AGILITY_SDK_DIR}/bin/x64/d3d12SDKLayers.dll
  ${DXC_DIR}/bin/x64/dxcompiler.dll
  ${DXC_DIR}/bin/x64/dxil.dll
  ${XESS_SDK_DIR}/bin/libxess.dll
  ${XESS_SDK_DIR}/bin/libxell.dll
  ${XESS_SDK_DIR}/bin/libxess_fg.dll
  ${DML_DIR}/bin/x64-win/DirectML.dll
  ${DML_DIR}/bin/x64-win/DirectML.Debug.dll
  ${DSTORAGE_DIR}/native/bin/x64/dstorage.dll
  ${DSTORAGE_DIR}/native/bin/x64/dstoragecore.dll
)

install(FILES
  ${D3D12_RUNTIME_FILES} DESTINATION Player/D3D12
)

# Install and rename License files
install(FILES ${AGILITY_SDK_DIR}/LICENSE.txt DESTINATION Player/D3D12 RENAME LICENSE_AgilitySDK.txt)
install(FILES ${DXC_DIR}/LICENSE-MS.txt DESTINATION Player/D3D12 RENAME LICENSE_DXC_dxil.txt)
install(FILES ${DXC_DIR}/LICENSE-LLVM.txt DESTINATION Player/D3D12 RENAME LICENSE_DXC_dxcompiler.txt)
install(FILES ${XESS_SDK_DIR}/LICENSE.txt DESTINATION Player/D3D12 RENAME LICENSE_XESS.txt)
install(FILES ${DML_DIR}/LICENSE.txt DESTINATION Player/D3D12 RENAME LICENSE_DirectML.txt)
install(FILES ${DSTORAGE_DIR}/LICENSE.txt DESTINATION Player/D3D12 RENAME LICENSE_DirectStorage.txt)
install(FILES ${NVAPI_DIR}/License.txt DESTINATION Player/D3D12 RENAME LICENSE_NvAPI.txt)
