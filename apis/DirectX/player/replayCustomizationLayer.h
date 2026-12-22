// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "pipelineLibraryService.h"
#include "gpuExecutionTracker.h"

#include <windows.h>
#include <wrl/client.h>
#include <set>
#include <unordered_map>
#include <unordered_set>

namespace gits {
namespace DirectX {

class PlayerManager;

class ReplayCustomizationLayer : public Layer {
public:
  ReplayCustomizationLayer(PlayerManager& manager);
  ~ReplayCustomizationLayer() override;
  void Pre(IUnknownReleaseCommand& command) override;
  void Post(IUnknownReleaseCommand& command) override;
  void Pre(xessD3D12ExecuteCommand& command) override;
  void Pre(xessDestroyContextCommand& command) override;
  void Post(IUnknownAddRefCommand& command) override;
  void Pre(D3D12CreateDeviceCommand& command) override;
  void Pre(IDXGISwapChainSetFullscreenStateCommand& command) override;
  void Pre(IDXGISwapChainGetFullscreenStateCommand& command) override;
  void Pre(IDXGIFactoryCreateSwapChainCommand& command) override;
  void Post(IDXGIFactoryCreateSwapChainCommand& command) override;
  void Pre(IDXGIFactory2CreateSwapChainForHwndCommand& command) override;
  void Post(IDXGIFactory2CreateSwapChainForHwndCommand& command) override;
  void Pre(CreateWindowMetaCommand& command) override;
  void Pre(IDXGISwapChainPresentCommand& command) override;
  void Pre(IDXGISwapChain1Present1Command& command) override;
  void Pre(IDXGISwapChainGetContainingOutputCommand& command) override;
  void Pre(IDXGISwapChainResizeBuffersCommand& command) override;
  void Post(IDXGISwapChainResizeBuffersCommand& command) override;
  void Pre(IDXGISwapChain3ResizeBuffers1Command& command) override;
  void Post(IDXGISwapChain3ResizeBuffers1Command& command) override;
  void Pre(IDXGIFactoryMakeWindowAssociationCommand& command) override;
  void Post(ID3D12ResourceMapCommand& command) override;
  void Post(ID3D12DeviceCreateDescriptorHeapCommand& command) override;
  void Pre(ID3D12DeviceCreateRenderTargetViewCommand& command) override;
  void Pre(ID3D12Device15TryCreateRenderTargetViewCommand& command) override;
  void Pre(ID3D12DeviceCreateShaderResourceViewCommand& command) override;
  void Pre(ID3D12DeviceCreateUnorderedAccessViewCommand& command) override;
  void Pre(ID3D12Device15TryCreateShaderResourceViewCommand& command) override;
  void Pre(ID3D12Device15TryCreateUnorderedAccessViewCommand& command) override;
  void Pre(ID3D12DeviceCreateDepthStencilViewCommand& command) override;
  void Pre(ID3D12Device15TryCreateDepthStencilViewCommand& command) override;
  void Pre(ID3D12Device8CreateSamplerFeedbackUnorderedAccessViewCommand& command) override;
  void Pre(ID3D12Device15TryCreateSamplerFeedbackUnorderedAccessViewCommand& command) override;
  void Pre(ID3D12DeviceCreateSamplerCommand& command) override;
  void Pre(ID3D12Device11CreateSampler2Command& command) override;
  void Pre(ID3D12Device15TryCreateSampler2Command& command) override;
  void Pre(ID3D12GraphicsCommandListSetGraphicsRootDescriptorTableCommand& command) override;
  void Pre(ID3D12GraphicsCommandListSetComputeRootDescriptorTableCommand& command) override;
  void Pre(ID3D12GraphicsCommandListOMSetRenderTargetsCommand& command) override;
  void Pre(ID3D12GraphicsCommandListClearDepthStencilViewCommand& command) override;
  void Pre(ID3D12GraphicsCommandListClearRenderTargetViewCommand& command) override;
  void Pre(ID3D12GraphicsCommandListClearUnorderedAccessViewUintCommand& command) override;
  void Pre(ID3D12GraphicsCommandListClearUnorderedAccessViewFloatCommand& command) override;
  void Pre(ID3D12DeviceCopyDescriptorsCommand& command) override;
  void Pre(ID3D12DeviceCopyDescriptorsSimpleCommand& command) override;
  void Pre(ID3D12FenceSetEventOnCompletionCommand& command) override;
  void Pre(ID3D12Device1SetEventOnMultipleFenceCompletionCommand& command) override;
  void Pre(ID3D12FenceGetCompletedValueCommand& command) override;
  void Post(ID3D12FenceGetCompletedValueCommand& command) override;
  void Post(WaitForFenceSignaledDeprecatedCommand& command) override;
  void Post(WaitForFenceSignaledCommand& command) override;
  void Post(ID3D12CommandQueueExecuteCommandListsCommand& command) override;
  void Post(ID3D12CommandQueueWaitCommand& command) override;
  void Post(ID3D12CommandQueueSignalCommand& command) override;
  void Post(ID3D12FenceSignalCommand& command) override;
  void Post(ID3D12DeviceCreateFenceCommand& command) override;
  void Post(ID3D12Device3EnqueueMakeResidentCommand& command) override;
  void Post(IDStorageQueueEnqueueSignalCommand& command) override;
  void Post(IDStorageQueue3EnqueueRequestsCommand& command) override;
  void Post(IDStorageQueueSubmitCommand& command) override;
  void Post(ID3D12DeviceCreateCommittedResourceCommand& command) override;
  void Post(ID3D12Device4CreateCommittedResource1Command& command) override;
  void Post(ID3D12Device8CreateCommittedResource2Command& command) override;
  void Post(ID3D12Device10CreateCommittedResource3Command& command) override;
  void Post(ID3D12Device16CreateCommittedResource4Command& command) override;
  void Post(ID3D12DeviceCreateReservedResourceCommand& command) override;
  void Post(ID3D12Device4CreateReservedResource1Command& command) override;
  void Post(ID3D12Device10CreateReservedResource2Command& command) override;
  void Post(ID3D12DeviceCreatePlacedResourceCommand& command) override;
  void Post(ID3D12Device8CreatePlacedResource1Command& command) override;
  void Post(ID3D12Device10CreatePlacedResource2Command& command) override;
  void Post(ID3D12Device16CreatePlacedResource3Command& command) override;
  void Post(ID3D12DeviceCreateHeapCommand& command) override;
  void Post(ID3D12Device4CreateHeap1Command& command) override;
  void Post(INTC_D3D12_CreateHeapCommand& command) override;
  void Pre(ID3D12Device3OpenExistingHeapFromAddressCommand& command) override;
  void Post(ID3D12Device3OpenExistingHeapFromAddressCommand& command) override;
  void Pre(ID3D12Device13OpenExistingHeapFromAddress1Command& command) override;
  void Post(ID3D12Device13OpenExistingHeapFromAddress1Command& command) override;
  void Pre(ID3D12GraphicsCommandListSetComputeRootConstantBufferViewCommand& command) override;
  void Pre(ID3D12GraphicsCommandListSetGraphicsRootConstantBufferViewCommand& command) override;
  void Pre(ID3D12GraphicsCommandListSetComputeRootShaderResourceViewCommand& command) override;
  void Pre(ID3D12GraphicsCommandListSetGraphicsRootShaderResourceViewCommand& command) override;
  void Pre(ID3D12GraphicsCommandListSetComputeRootUnorderedAccessViewCommand& command) override;
  void Pre(ID3D12GraphicsCommandListSetGraphicsRootUnorderedAccessViewCommand& command) override;
  void Pre(ID3D12GraphicsCommandListSetPipelineStateCommand& command) override;
  void Pre(ID3D12GraphicsCommandList4SetPipelineState1Command& command) override;
  void Pre(ID3D12DeviceCreateConstantBufferViewCommand& command) override;
  void Pre(ID3D12Device15TryCreateConstantBufferViewCommand& command) override;
  void Pre(ID3D12GraphicsCommandListIASetIndexBufferCommand& command) override;
  void Pre(ID3D12GraphicsCommandListIASetVertexBuffersCommand& command) override;
  void Pre(ID3D12GraphicsCommandListSOSetTargetsCommand& command) override;
  void Pre(ID3D12GraphicsCommandList2WriteBufferImmediateCommand& command) override;
  void Pre(ID3D12DeviceCheckFeatureSupportCommand& command) override;
  void Pre(ID3D12Device16CheckFeatureSupport1Command& command) override;
  void Pre(ID3D12CommandListRaytracing2ExecuteIndirectRTASOperationsCommand& command) override;
  void Pre(ID3D12Device5GetRaytracingAccelerationStructurePrebuildInfoCommand& command) override;
  void Pre(ID3D12Device1CreatePipelineLibraryCommand& command) override;
  void Pre(ID3D12ObjectGetPrivateDataCommand& command) override;
  void Pre(ID3D12ObjectSetNameCommand& command) override;
  void Pre(ID3D12ObjectSetPrivateDataCommand& command) override;
  void Pre(ID3D12ObjectSetPrivateDataInterfaceCommand& command) override;
  void Pre(IDXGIObjectSetPrivateDataCommand& command) override;
  void Pre(IDXGIObjectSetPrivateDataInterfaceCommand& command) override;
  void Pre(ID3D12PipelineLibrarySerializeCommand& command) override;
  void Pre(ID3D12PipelineLibraryGetSerializedSizeCommand& command) override;
  void Pre(ID3D12PipelineLibraryStorePipelineCommand& command) override;
  void Pre(ID3D12DeviceCreateGraphicsPipelineStateCommand& command) override;
  void Pre(ID3D12PipelineLibraryLoadGraphicsPipelineCommand& command) override;
  void Pre(ID3D12DeviceCreateComputePipelineStateCommand& command) override;
  void Pre(ID3D12PipelineLibraryLoadComputePipelineCommand& command) override;
  void Pre(ID3D12Device2CreatePipelineStateCommand& command) override;
  void Pre(ID3D12PipelineLibrary1LoadPipelineCommand& command) override;
  void Pre(ID3D12PipelineStateGetCachedBlobCommand& command) override;
  void Pre(IDXGIAdapter3RegisterVideoMemoryBudgetChangeNotificationEventCommand& command) override;
  void Pre(ID3D12DeviceGetAdapterLuidCommand& command) override;
  void Post(ID3D12DeviceGetAdapterLuidCommand& command) override;
  void Pre(IDXGIAdapterEnumOutputsCommand& command) override;
  void Pre(IDXGIAdapterGetDescCommand& command) override;
  void Post(IDXGIAdapterGetDescCommand& command) override;
  void Pre(IDXGIAdapterCheckInterfaceSupportCommand& command) override;
  void Pre(IDXGIAdapter1GetDesc1Command& command) override;
  void Post(IDXGIAdapter1GetDesc1Command& command) override;
  void Pre(IDXGIAdapter2GetDesc2Command& command) override;
  void Post(IDXGIAdapter2GetDesc2Command& command) override;
  void Pre(IDXGIAdapter3QueryVideoMemoryInfoCommand& command) override;
  void Pre(
      IDXGIAdapter3RegisterHardwareContentProtectionTeardownStatusEventCommand& command) override;
  void Pre(IDXGIAdapter3SetVideoMemoryReservationCommand& command) override;
  void Pre(IDXGIAdapter3UnregisterHardwareContentProtectionTeardownStatusCommand& command) override;
  void Pre(IDXGIAdapter3UnregisterVideoMemoryBudgetChangeNotificationCommand& command) override;
  void Pre(IDXGIAdapter4GetDesc3Command& command) override;
  void Post(IDXGIAdapter4GetDesc3Command& command) override;
  void Pre(IDXGIFactory4EnumAdapterByLuidCommand& command) override;
  void Pre(IDXGIOutputFindClosestMatchingModeCommand& command) override;
  void Pre(IDXGIOutputGetDescCommand& command) override;
  void Pre(IDXGIOutputGetDisplayModeListCommand& command) override;
  void Pre(IDXGIOutputGetDisplaySurfaceDataCommand& command) override;
  void Pre(IDXGIOutputGetFrameStatisticsCommand& command) override;
  void Pre(IDXGIOutputGetGammaControlCommand& command) override;
  void Pre(IDXGIOutputGetGammaControlCapabilitiesCommand& command) override;
  void Pre(IDXGIOutputReleaseOwnershipCommand& command) override;
  void Pre(IDXGIOutputSetDisplaySurfaceCommand& command) override;
  void Pre(IDXGIOutputSetGammaControlCommand& command) override;
  void Pre(IDXGIOutputTakeOwnershipCommand& command) override;
  void Pre(IDXGIOutputWaitForVBlankCommand& command) override;
  void Pre(IDXGIOutput1DuplicateOutputCommand& command) override;
  void Pre(IDXGIOutput1FindClosestMatchingMode1Command& command) override;
  void Pre(IDXGIOutput1GetDisplayModeList1Command& command) override;
  void Pre(IDXGIOutput1GetDisplaySurfaceData1Command& command) override;
  void Pre(IDXGIOutput2SupportsOverlaysCommand& command) override;
  void Pre(IDXGIOutput3CheckOverlaySupportCommand& command) override;
  void Pre(IDXGIOutput4CheckOverlayColorSpaceSupportCommand& command) override;
  void Pre(IDXGIOutput5DuplicateOutput1Command& command) override;
  void Pre(IDXGIOutput6CheckHardwareCompositionSupportCommand& command) override;
  void Pre(IDXGIOutput6GetDesc1Command& command) override;
  void Pre(IDXGIInfoQueueAddStorageFilterEntriesCommand& command) override;
  void Pre(ID3D12InfoQueueAddStorageFilterEntriesCommand& command) override;
  void Pre(ID3D12InfoQueuePushStorageFilterCommand& command) override;
  void Pre(ID3D12Device12GetResourceAllocationInfo3Command& command) override;
  void Pre(ID3D12Device16GetResourceAllocationInfo4Command& command) override;
  void Pre(ID3D12Resource3GetCastableFormatsCommand& command) override;
  void Pre(ID3D12DeviceExecuteTileMappingsRegisterResourceLayoutsCommand& command) override;
  void Post(ID3D12DeviceExecuteTileMappingsRegisterResourceLayoutsCommand& command) override;
  void Pre(ID3D12DeviceExecuteTileMappingsRegisterHeapLayoutsCommand& command) override;
  void Post(ID3D12DeviceExecuteTileMappingsRegisterHeapLayoutsCommand& command) override;
  void Pre(ID3D12DeviceDumpFileSetDumpFileCallbacksCommand& command) override;
  void Pre(ID3D12ShaderCacheSession1FindValue1Command& command) override;
  void Pre(ID3D12StateObjectDatabase1EnumeratePipelineStatesCommand& command) override;
  void Pre(ID3D12StateObjectDatabase1EnumerateStateObjectsCommand& command) override;
  void Pre(ID3D12StateObjectDatabase1GetStateObjectDependenciesCommand& command) override;
  void Pre(ID3D12StateObjectDatabase1GetApplicationDesc1Command& command) override;
  void Pre(ID3D12StateObjectDatabase1FindPipelineStateDesc1Command& command) override;
  void Pre(ID3D12StateObjectDatabase1FindStateObjectDesc1Command& command) override;
  void Pre(ID3D12GraphicsCommandListResolveQueryDataCommand& command) override;
  void Pre(ID3D12DeviceCreateCommandQueueCommand& command) override;
  void Pre(ID3D12DeviceCreateCommandAllocatorCommand& command) override;
  void Pre(ID3D12DeviceCreateCommandListCommand& command) override;
  void Pre(IDMLDeviceCreateBindingTableCommand& command) override;
  void Pre(IDMLBindingTableResetCommand& command) override;
  void Pre(D3D12CreateVersionedRootSignatureDeserializerCommand& c) override;
  void Pre(ID3D12GraphicsCommandList4BeginRenderPassCommand& command) override;
  void Pre(ID3D12GraphicsCommandList7BarrierCommand& command) override;
  void Pre(ID3D12GraphicsCommandList11WaitBarrierCommand& command) override;
  void Pre(ID3D12GraphicsCommandList11SignalBarrierCommand& command) override;
  void Pre(ID3D12TileMappingQueueSignalCommand& command) override;
  void Pre(ID3D12TileMappingQueueWaitCommand& command) override;
  void Pre(ID3D12GraphicsCommandList4BuildRaytracingAccelerationStructureCommand& command) override;
  void Pre(ID3D12GraphicsCommandList4CopyRaytracingAccelerationStructureCommand& command) override;
  void Pre(ID3D12GraphicsCommandList4EmitRaytracingAccelerationStructurePostbuildInfoCommand&
               command) override;
  void Pre(ID3D12GraphicsCommandList4DispatchRaysCommand& command) override;
  void Pre(D3D12CreateRootSignatureDeserializerCommand& command) override;
  void Pre(ID3D12DeviceOpenSharedHandleCommand& command) override;
  void Pre(ID3DBlobGetBufferPointerCommand& command) override;
  void Pre(ID3DBlobGetBufferSizeCommand& command) override;
  void Pre(ID3D12SDKConfigurationSetSDKVersionCommand& command) override;
  void Pre(ID3D12GraphicsCommandListPreviewConvertLinearAlgebraMatrixCommand& command) override;
  void Pre(ID3D12CommandListGpuCopyDescriptorsCopyDescriptorsCommand& command) override;
  void Pre(INTC_D3D12_SetApplicationInfoCommand& command) override;
  void Pre(INTC_D3D12_CreateDeviceExtensionContextCommand& command) override;
  void Pre(INTC_D3D12_CreateDeviceExtensionContext1Command& command) override;
  void Pre(INTC_D3D12_CreateDeviceExtensionContext2Command& command) override;
  void Pre(INTC_D3D12_GetSupportedVersionsCommand& command) override;
  void Pre(NvAPI_D3D12_SetCreatePipelineStateOptionsCommand& command) override;
  void Pre(NvAPI_D3D12_SetNvShaderExtnSlotSpaceCommand& command) override;
  void Pre(NvAPI_D3D12_SetNvShaderExtnSlotSpaceLocalThreadCommand& command) override;
  void Pre(NvAPI_D3D12_BuildRaytracingAccelerationStructureExCommand& command) override;
  void Pre(NvAPI_D3D12_BuildRaytracingOpacityMicromapArrayCommand& command) override;
  void Pre(NvAPI_D3D12_RaytracingExecuteMultiIndirectClusterOperationCommand& command) override;
  void Pre(NvAPI_D3D12_BuildRaytracingPartitionedTlasIndirectCommand& command) override;
  void Pre(ID3D12InfoQueueSetBreakOnCategoryCommand& command) override;
  void Pre(ID3D12InfoQueueSetBreakOnSeverityCommand& command) override;
  void Pre(ID3D12InfoQueueSetBreakOnIDCommand& command) override;
  void Pre(IDXGIInfoQueueSetBreakOnCategoryCommand& command) override;
  void Pre(IDXGIInfoQueueSetBreakOnSeverityCommand& command) override;
  void Pre(IDXGIInfoQueueSetBreakOnIDCommand& command) override;
  void Post(CreateDXGIFactory2Command& command) override;
  void Post(CreateWindowMetaCommand& command) override;
  void Pre(xefgSwapChainD3D12InitFromSwapChainDescCommand& command) override;
  void Pre(xefgSwapChainSetLoggingCallbackCommand& command) override;
  void Pre(xessSetLoggingCallbackCommand& command) override;
  void Pre(xellSetLoggingCallbackCommand& command) override;
  void Pre(ID3D12ApplicationIdentitySetApplicationIdentityCommand& command) override;
  void Pre(ID3DDestructionNotifierRegisterDestructionCallbackCommand& command) override;
  void Pre(ID3DDestructionNotifierUnregisterDestructionCallbackCommand& command) override;

private:
  struct NvAPIShaderExtnSlot {
    ObjectKey DeviceKey{};
    unsigned UavSlot{};
    unsigned UavSpace{};

    bool operator==(const NvAPIShaderExtnSlot& other) const {
      return DeviceKey == other.DeviceKey && UavSlot == other.UavSlot && UavSpace == other.UavSpace;
    }
  };

private:
  void ResolveOffscreenBufferSize(ObjectKey swapChainKey, UINT& width, UINT& height);
  void FillGpuAddressArgument(D3D12_GPU_VIRTUAL_ADDRESS_Argument& arg);
  void FillGpuDescriptorHandleArgument(DescriptorHandleArgument<D3D12_GPU_DESCRIPTOR_HANDLE>& arg);
  void FillCpuDescriptorHandleArgument(DescriptorHandleArgument<D3D12_CPU_DESCRIPTOR_HANDLE>& arg);
  void UpdateDescriptorHeapBarriers(D3D12_BARRIER_GROUPs_Argument& arg);
  void WaitForFence(CommandKey commandKey,
                    ObjectKey fenceKey,
                    ID3D12Fence* fence,
                    UINT64 fenceValue);
  void WaitForFenceIncremental(CommandKey commandKey, ID3D12Fence* fence, UINT64 fenceValue);
  void WaitForFenceNonIncremental(CommandKey commandKey,
                                  ObjectKey fenceKey,
                                  ID3D12Fence* fence,
                                  UINT64 fenceValue);
  void RemoveCachedPso(D3D12_PIPELINE_STATE_STREAM_DESC& desc);

private:
  PlayerManager& m_Manager;
  PipelineLibraryService& m_PipelineLibraryService;
  HANDLE m_WaitForFenceEvent{};
  UINT64 m_CapturedFenceValue{};
  std::set<ObjectKey> m_XessCommandLists;
  std::unordered_set<ObjectKey> m_XessQueues;
  Microsoft::WRL::ComPtr<ID3D12Fence> m_XessProgressFence;
  UINT64 m_XessSubmittedValue{};
  ObjectKey m_XessFenceKey{};
  std::vector<NvAPIShaderExtnSlot> m_NvapiShaderExtnSlotsUsed;
  bool m_UseAddressPinning{};
  bool m_NonIncrementalFenceWait{};
  bool m_AfterAddRef{};
  ULONG m_StreamReleaseResult{};
  HWND m_Hwnd{};
  // Offscreen replay has no window to take a size from. These track what the window client size
  // would be, keyed by the captured HWND, to resolve zero swapchain dimensions.
  std::unordered_map<HWND, SIZE> m_CapturedWindowSizes;
  std::unordered_map<ObjectKey, HWND> m_SwapChainCapturedWindows;
  std::unordered_set<ObjectKey> m_ExclusiveFullscreenSwapChains;
  GpuExecutionTracker m_GpuExecutionTracker;
  // Tracked fence values when a frame loop starts, put back when the loop rewinds the fences.
  std::unordered_map<ObjectKey, UINT64> m_LoopStartFenceValues;
  std::vector<unsigned> m_FrameLoopSubscriptions;
  std::vector<DXGI_FORMAT> m_CastableFormats;
  std::vector<UINT> m_CapturedLayoutIndexes;
};

} // namespace DirectX
} // namespace gits
