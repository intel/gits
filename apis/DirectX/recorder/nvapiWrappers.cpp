// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "captureManager.h"
#include "nvapiWrappers.h"
#include "commandsCustom.h"
#include "interfaceArgumentUpdaters.h"
#include "log.h"

namespace gits {
namespace DirectX {

void* nvapi_QueryInterfaceWrapper(unsigned int id) {
  auto& manager = CaptureManager::Get();

  const auto& nvapiFunctionIds = manager.GetNvAPIFunctionIds();
  for (const auto& [functionName, functionId] : nvapiFunctionIds) {
    if (functionId == id) {
      LOG_VERBOSE << functionName;
      break;
    }
  }

  auto result = manager.GetNvAPIDispatchTable().nvapi_QueryInterface(id);

  return result;
}

NvAPI_Status NvAPI_InitializeWrapper() {
  NvAPI_Status result{};

  auto& manager = CaptureManager::Get();
  if (auto atTopOfStack = AtTopOfStackLocal()) {

    NvAPI_InitializeCommand command(GetCurrentThreadId());

    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      result = manager.GetNvAPIDispatchTable().NvAPI_Initialize();
    }
    command.m_Result.Value = result;
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    result = manager.GetNvAPIDispatchTable().NvAPI_Initialize();
  }

  return result;
}

NvAPI_Status NvAPI_UnloadWrapper() {
  NvAPI_Status result{};

  auto& manager = CaptureManager::Get();
  if (auto atTopOfStack = AtTopOfStackLocal()) {

    NvAPI_UnloadCommand command(GetCurrentThreadId());

    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      result = manager.GetNvAPIDispatchTable().NvAPI_Unload();
    }
    command.m_Result.Value = result;
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    result = manager.GetNvAPIDispatchTable().NvAPI_Unload();
  }

  return result;
}

NvAPI_Status NvAPI_D3D12_SetCreatePipelineStateOptionsWrapper(
    ID3D12Device5* pDevice, const NVAPI_D3D12_SET_CREATE_PIPELINE_STATE_OPTIONS_PARAMS* pState) {
  NvAPI_Status result{};

  auto& manager = CaptureManager::Get();
  if (auto atTopOfStack = AtTopOfStackLocal()) {
    GITS_ASSERT(pState->version == NVAPI_D3D12_SET_CREATE_PIPELINE_STATE_OPTIONS_PARAMS_VER);

    NvAPI_D3D12_SetCreatePipelineStateOptionsCommand command(GetCurrentThreadId(), pDevice, pState);

    UpdateInterface(command.m_pDevice, pDevice);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      result = manager.GetNvAPIDispatchTable().NvAPI_D3D12_SetCreatePipelineStateOptions(pDevice,
                                                                                         pState);
    }
    command.m_Result.Value = result;
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    result =
        manager.GetNvAPIDispatchTable().NvAPI_D3D12_SetCreatePipelineStateOptions(pDevice, pState);
  }

  return result;
}

NvAPI_Status NvAPI_D3D12_SetNvShaderExtnSlotSpaceWrapper(IUnknown* pDev,
                                                         NvU32 uavSlot,
                                                         NvU32 uavSpace) {
  NvAPI_Status result{};

  auto& manager = CaptureManager::Get();
  if (auto atTopOfStack = AtTopOfStackLocal()) {
    NvAPI_D3D12_SetNvShaderExtnSlotSpaceCommand command(GetCurrentThreadId(), pDev, uavSlot,
                                                        uavSpace);

    UpdateInterface(command.m_pDev, pDev);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      result = manager.GetNvAPIDispatchTable().NvAPI_D3D12_SetNvShaderExtnSlotSpace(pDev, uavSlot,
                                                                                    uavSpace);
    }
    command.m_Result.Value = result;
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    result = manager.GetNvAPIDispatchTable().NvAPI_D3D12_SetNvShaderExtnSlotSpace(pDev, uavSlot,
                                                                                  uavSpace);
  }

  return result;
}

NvAPI_Status NvAPI_D3D12_SetNvShaderExtnSlotSpaceLocalThreadWrapper(IUnknown* pDev,
                                                                    NvU32 uavSlot,
                                                                    NvU32 uavSpace) {
  NvAPI_Status result{};

  auto& manager = CaptureManager::Get();
  if (auto atTopOfStack = AtTopOfStackLocal()) {
    NvAPI_D3D12_SetNvShaderExtnSlotSpaceLocalThreadCommand command(GetCurrentThreadId(), pDev,
                                                                   uavSlot, uavSpace);

    UpdateInterface(command.m_pDev, pDev);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      result = manager.GetNvAPIDispatchTable().NvAPI_D3D12_SetNvShaderExtnSlotSpaceLocalThread(
          pDev, uavSlot, uavSpace);
    }
    command.m_Result.Value = result;
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    result = manager.GetNvAPIDispatchTable().NvAPI_D3D12_SetNvShaderExtnSlotSpaceLocalThread(
        pDev, uavSlot, uavSpace);
  }

  return result;
}

NvAPI_Status NvAPI_D3D12_BuildRaytracingAccelerationStructureExWrapper(
    ID3D12GraphicsCommandList4* pCommandList,
    const NVAPI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_EX_PARAMS* pParams) {
  NvAPI_Status result{};

  auto& manager = CaptureManager::Get();
  if (auto atTopOfStack = AtTopOfStackLocal()) {
    GITS_ASSERT(pParams->version == NVAPI_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_EX_PARAMS_VER);

    NvAPI_D3D12_BuildRaytracingAccelerationStructureExCommand command(GetCurrentThreadId(),
                                                                      pCommandList, pParams);

    UpdateInterface(command.m_pCommandList, pCommandList);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      result = manager.GetNvAPIDispatchTable().NvAPI_D3D12_BuildRaytracingAccelerationStructureEx(
          command.m_pCommandList.Value, pParams);
    }
    command.m_Result.Value = result;
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    result = manager.GetNvAPIDispatchTable().NvAPI_D3D12_BuildRaytracingAccelerationStructureEx(
        pCommandList, pParams);
  }

  return result;
}

NvAPI_Status NvAPI_D3D12_BuildRaytracingOpacityMicromapArrayWrapper(
    ID3D12GraphicsCommandList4* pCommandList,
    NVAPI_BUILD_RAYTRACING_OPACITY_MICROMAP_ARRAY_PARAMS* pParams) {
  NvAPI_Status result{};

  auto& manager = CaptureManager::Get();
  if (auto atTopOfStack = AtTopOfStackLocal()) {
    GITS_ASSERT(pParams->version == NVAPI_BUILD_RAYTRACING_OPACITY_MICROMAP_ARRAY_PARAMS_VER);

    NvAPI_D3D12_BuildRaytracingOpacityMicromapArrayCommand command(GetCurrentThreadId(),
                                                                   pCommandList, pParams);

    UpdateInterface(command.m_pCommandList, pCommandList);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      result = manager.GetNvAPIDispatchTable().NvAPI_D3D12_BuildRaytracingOpacityMicromapArray(
          command.m_pCommandList.Value, pParams);
    }
    command.m_Result.Value = result;
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    result = manager.GetNvAPIDispatchTable().NvAPI_D3D12_BuildRaytracingOpacityMicromapArray(
        pCommandList, pParams);
  }

  return result;
}

NvAPI_Status NvAPI_D3D12_RelocateRaytracingOpacityMicromapArrayWrapper(
    ID3D12GraphicsCommandList4* pCommandList,
    const NVAPI_RELOCATE_RAYTRACING_OPACITY_MICROMAP_ARRAY_PARAMS* pParams) {
  static bool logged = false;
  if (!logged) {
    LOG_ERROR << "NvAPI_D3D12_RelocateRaytracingOpacityMicromapArray not handled!";
    logged = true;
  }
  auto& manager = CaptureManager::Get();
  return manager.GetNvAPIDispatchTable().NvAPI_D3D12_RelocateRaytracingOpacityMicromapArray(
      pCommandList, pParams);
}

NvAPI_Status NvAPI_D3D12_EmitRaytracingOpacityMicromapArrayPostbuildInfoWrapper(
    ID3D12GraphicsCommandList4* pCommandList,
    const NVAPI_EMIT_RAYTRACING_OPACITY_MICROMAP_ARRAY_POSTBUILD_INFO_PARAMS* pParams) {
  static bool logged = false;
  if (!logged) {
    LOG_ERROR << "NvAPI_D3D12_EmitRaytracingOpacityMicromapArrayPostbuildInfo not handled!";
    logged = true;
  }
  auto& manager = CaptureManager::Get();
  return manager.GetNvAPIDispatchTable()
      .NvAPI_D3D12_EmitRaytracingOpacityMicromapArrayPostbuildInfo(pCommandList, pParams);
}

NvAPI_Status NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperationWrapper(
    ID3D12GraphicsCommandList4* pCommandList,
    const NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS* pParams) {
  NvAPI_Status result{};

  auto& manager = CaptureManager::Get();
  if (auto atTopOfStack = AtTopOfStackLocal()) {
    GITS_ASSERT(!pParams ||
                pParams->version ==
                    NVAPI_RAYTRACING_EXECUTE_MULTI_INDIRECT_CLUSTER_OPERATION_PARAMS_VER);

    NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperationCommand command(
        GetCurrentThreadId(), pCommandList, pParams);

    UpdateInterface(command.m_pCommandList, pCommandList);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      result = manager.GetNvAPIDispatchTable()
                   .NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperation(
                       command.m_pCommandList.Value, pParams);
    }
    command.m_Result.Value = result;
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    result =
        manager.GetNvAPIDispatchTable().NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperation(
            pCommandList, pParams);
  }

  return result;
}

NvAPI_Status NvAPI_D3D12_BuildRaytracingPartitionedTlasIndirectWrapper(
    ID3D12GraphicsCommandList4* pCommandList,
    const NVAPI_BUILD_RAYTRACING_PARTITIONED_TLAS_INDIRECT_PARAMS* pParams) {
  auto& manager = CaptureManager::Get();
  auto build = manager.GetNvAPIDispatchTable().NvAPI_D3D12_BuildRaytracingPartitionedTlasIndirect;
  NvAPI_Status result{};
  if (auto atTopOfStack = AtTopOfStackLocal()) {
    GITS_ASSERT(!pParams ||
                pParams->version == NVAPI_BUILD_RAYTRACING_PARTITIONED_TLAS_INDIRECT_PARAMS_VER);

    NvAPI_D3D12_BuildRaytracingPartitionedTlasIndirectCommand command(GetCurrentThreadId(),
                                                                      pCommandList, pParams);
    UpdateInterface(command.m_pCommandList, pCommandList);
    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      result = build(command.m_pCommandList.Value, pParams);
    }
    command.m_Result.Value = result;
    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    result = build(pCommandList, pParams);
  }
  return result;
}

} // namespace DirectX
} // namespace gits
