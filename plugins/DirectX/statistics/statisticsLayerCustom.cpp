// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "statisticsLayerAuto.h"
#include "keyUtils.h"

namespace gits {
namespace DirectX {

StatisticsLayer::StatisticsLayer(const StatisticsConfig& cfg, gits::MessageBus& msgBus)
    : Layer("StatisticsPlugin"), m_StatisticsService(cfg, msgBus) {}

void StatisticsLayer::Post(IDXGISwapChainPresentCommand& command) {
  m_StatisticsService.PresentCommand("IDXGISwapChain::Present",
                                     command.m_Flags.Value & DXGI_PRESENT_TEST,
                                     IsStateRestoreKey(command.Key));
}

void StatisticsLayer::Post(IDXGISwapChain1Present1Command& command) {
  m_StatisticsService.PresentCommand("IDXGISwapChain1::Present1",
                                     command.m_PresentFlags.Value & DXGI_PRESENT_TEST,
                                     IsStateRestoreKey(command.Key));
}

void StatisticsLayer::Post(StateRestoreBeginCommand& c) {}

void StatisticsLayer::Post(StateRestoreEndCommand& c) {
  m_StatisticsService.StateRestoreEnd();
}

void StatisticsLayer::Post(MarkerUInt64Command& c) {}

void StatisticsLayer::Post(CreateWindowMetaCommand& command) {
  m_StatisticsService.Command("CreateWindowMeta");
}

void StatisticsLayer::Post(MappedDataMetaCommand& command) {
  m_StatisticsService.Command("MappedDataMeta");
}

void StatisticsLayer::Post(CreateHeapAllocationMetaCommand& command) {
  m_StatisticsService.Command("CreateHeapAllocationMeta");
}

void StatisticsLayer::Post(WaitForFenceSignaledDeprecatedCommand& command) {
  m_StatisticsService.Command("WaitForFenceSignaled");
}

void StatisticsLayer::Post(WaitForFenceSignaledCommand& command) {
  m_StatisticsService.Command("WaitForFenceSignaled");
}

void StatisticsLayer::Post(DllContainerMetaCommand& command) {
  m_StatisticsService.Command("DllContainerMeta");
}

void StatisticsLayer::Post(IUnknownQueryInterfaceCommand& command) {
  m_StatisticsService.Command("IUnknown::QueryInterface");
}

void StatisticsLayer::Post(IUnknownAddRefCommand& command) {
  m_StatisticsService.Command("IUnknown::AddRef");
}

void StatisticsLayer::Post(IUnknownReleaseCommand& command) {
  m_StatisticsService.Command("IUnknown::Release");
}

void StatisticsLayer::Post(INTC_D3D12_CreateDeviceExtensionContextCommand& command) {
  m_StatisticsService.Command("INTC_D3D12_CreateDeviceExtensionContext");
}

void StatisticsLayer::Post(INTC_D3D12_CreateDeviceExtensionContext1Command& command) {
  m_StatisticsService.Command("INTC_D3D12_CreateDeviceExtensionContext1");
}

void StatisticsLayer::Post(INTC_D3D12_CreateDeviceExtensionContext2Command& command) {
  m_StatisticsService.Command("INTC_D3D12_CreateDeviceExtensionContext2");
}

void StatisticsLayer::Post(INTC_D3D12_SetApplicationInfoCommand& command) {
  m_StatisticsService.Command("INTC_D3D12_SetApplicationInfo");
}

void StatisticsLayer::Post(INTC_DestroyDeviceExtensionContextCommand& command) {
  m_StatisticsService.Command("INTC_DestroyDeviceExtensionContext");
}

void StatisticsLayer::Post(INTC_D3D12_SetFeatureSupportCommand& command) {
  m_StatisticsService.Command("INTC_D3D12_SetFeatureSupport");
}

void StatisticsLayer::Post(INTC_D3D12_CreateComputePipelineStateCommand& command) {
  m_StatisticsService.Command("INTC_D3D12_CreateComputePipelineState");
}

void StatisticsLayer::Post(INTC_D3D12_CreatePlacedResourceCommand& command) {
  m_StatisticsService.Command("INTC_D3D12_CreatePlacedResource");
}

void StatisticsLayer::Post(INTC_D3D12_CreateCommittedResourceCommand& command) {
  m_StatisticsService.Command("INTC_D3D12_CreateCommittedResource");
}

void StatisticsLayer::Post(INTC_D3D12_CreateReservedResourceCommand& command) {
  m_StatisticsService.Command("INTC_D3D12_CreateReservedResource");
}

void StatisticsLayer::Post(INTC_D3D12_CreateCommandQueueCommand& command) {
  m_StatisticsService.Command("INTC_D3D12_CreateCommandQueue");
}

void StatisticsLayer::Post(INTC_D3D12_CreateHeapCommand& command) {
  m_StatisticsService.Command("INTC_D3D12_CreateHeap");
}

void StatisticsLayer::Post(NvAPI_InitializeCommand& command) {
  m_StatisticsService.Command("NvAPI_Initialize");
}

void StatisticsLayer::Post(NvAPI_UnloadCommand& command) {
  m_StatisticsService.Command("NvAPI_Unload");
}

void StatisticsLayer::Post(NvAPI_D3D12_SetCreatePipelineStateOptionsCommand& command) {
  m_StatisticsService.Command("NvAPI_D3D12_SetCreatePipelineStateOptions");
}

void StatisticsLayer::Post(NvAPI_D3D12_SetNvShaderExtnSlotSpaceCommand& command) {
  m_StatisticsService.Command("NvAPI_D3D12_SetNvShaderExtnSlotSpace");
}

void StatisticsLayer::Post(NvAPI_D3D12_SetNvShaderExtnSlotSpaceLocalThreadCommand& command) {
  m_StatisticsService.Command("NvAPI_D3D12_SetNvShaderExtnSlotSpaceLocalThread");
}

void StatisticsLayer::Post(NvAPI_D3D12_BuildRaytracingAccelerationStructureExCommand& command) {
  m_StatisticsService.Command("NvAPI_D3D12_BuildRaytracingAccelerationStructureEx");
}

void StatisticsLayer::Post(NvAPI_D3D12_BuildRaytracingOpacityMicromapArrayCommand& command) {
  m_StatisticsService.Command("NvAPI_D3D12_BuildRaytracingOpacityMicromapArray");
}

void StatisticsLayer::Post(
    NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperationCommand& command) {
  m_StatisticsService.Command("NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperation");
}

void StatisticsLayer::Post(NvAPI_D3D12_BuildRaytracingPartitionedTlasIndirectCommand& command) {
  m_StatisticsService.Command("NvAPI_D3D12_BuildRaytracingPartitionedTlasIndirect");
}

} // namespace DirectX
} // namespace gits
