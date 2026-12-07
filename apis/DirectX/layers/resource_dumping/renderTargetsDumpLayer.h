// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "renderTargetsDump.h"
#include "bit_range.h"
#include "resourceStateTracker.h"

#include <unordered_map>
#include <map>
#include <set>
#include <d3d12.h>

namespace gits {
namespace DirectX {

class RenderTargetsDumpLayer : public Layer {
public:
  RenderTargetsDumpLayer();
  ~RenderTargetsDumpLayer();
  void Post(StateRestoreBeginCommand& c) override;
  void Post(StateRestoreEndCommand& c) override;
  void Post(ID3D12DeviceCreateRenderTargetViewCommand& c) override;
  void Post(ID3D12DeviceCreateDepthStencilViewCommand& c) override;
  void Post(ID3D12Device15TryCreateRenderTargetViewCommand& c) override;
  void Post(ID3D12Device15TryCreateDepthStencilViewCommand& c) override;
  void Post(ID3D12DeviceCopyDescriptorsSimpleCommand& c) override;
  void Post(ID3D12DeviceCopyDescriptorsCommand& c) override;
  void Post(ID3D12GraphicsCommandListOMSetRenderTargetsCommand& c) override;
  void Post(ID3D12GraphicsCommandListDrawInstancedCommand& c) override;
  void Post(ID3D12GraphicsCommandListDrawIndexedInstancedCommand& c) override;
  void Post(ID3D12CommandQueueExecuteCommandListsCommand& c) override;
  void Post(ID3D12CommandQueueWaitCommand& c) override;
  void Post(ID3D12CommandQueueSignalCommand& c) override;
  void Post(IDStorageQueueEnqueueSignalCommand& c) override;
  void Post(IDStorageQueue3EnqueueRequestsCommand& c) override;
  void Post(IDStorageQueueSubmitCommand& c) override;
  void Post(ID3D12FenceSignalCommand& c) override;
  void Post(ID3D12DeviceCreateFenceCommand& c) override;
  void Post(ID3D12Device3EnqueueMakeResidentCommand& c) override;
  void Post(IDXGISwapChainPresentCommand& c) override;
  void Post(IDXGISwapChain1Present1Command& c) override;
  void Post(ID3D12DeviceCreateCommittedResourceCommand& c) override;
  void Post(ID3D12Device4CreateCommittedResource1Command& c) override;
  void Post(ID3D12Device8CreateCommittedResource2Command& c) override;
  void Post(ID3D12Device10CreateCommittedResource3Command& c) override;
  void Post(ID3D12Device16CreateCommittedResource4Command& c) override;
  void Post(INTC_D3D12_CreateCommittedResourceCommand& c) override;
  void Post(ID3D12DeviceCreatePlacedResourceCommand& c) override;
  void Post(ID3D12Device8CreatePlacedResource1Command& c) override;
  void Post(ID3D12Device10CreatePlacedResource2Command& c) override;
  void Post(ID3D12Device16CreatePlacedResource3Command& c) override;
  void Post(INTC_D3D12_CreatePlacedResourceCommand& c) override;
  void Post(ID3D12DeviceCreateReservedResourceCommand& c) override;
  void Post(ID3D12Device4CreateReservedResource1Command& c) override;
  void Post(ID3D12Device10CreateReservedResource2Command& c) override;
  void Post(INTC_D3D12_CreateReservedResourceCommand& c) override;
  void Post(ID3D12GraphicsCommandListResourceBarrierCommand& c) override;
  void Post(ID3D12GraphicsCommandList7BarrierCommand& c) override;
  void Post(ID3D12GraphicsCommandList11WaitBarrierCommand& c) override;
  void Post(ID3D12GraphicsCommandList11SignalBarrierCommand& c) override;

private:
  std::wstring m_DumpPath;
  RenderTargetsDump m_ResourceDump;
  BitRange m_FrameRange;
  BitRange m_DrawRange;
  bool m_DryRun{};
  unsigned m_DrawCount{};
  unsigned m_ExecuteCount{};
  std::unordered_map<ObjectKey, unsigned> m_DrawCountByCommandList;
  ResourceStateTracker m_ResourceStateTracker;
  unsigned m_CurrentFrame{1};

  struct RenderTarget {
    unsigned Slot{};
    ID3D12Resource* Resource{};
    ObjectKey ResourceKey{};
    bool IsDesc{};
    D3D12_RENDER_TARGET_VIEW_DESC Desc{};
  };
  struct DepthStencil {
    ID3D12Resource* Resource{};
    ObjectKey ResourceKey{};
    bool IsDesc{};
    D3D12_DEPTH_STENCIL_VIEW_DESC Desc{};
  };
  std::map<std::pair<ObjectKey, unsigned>, RenderTarget> m_RenderTargetsByDescriptorHandle;
  std::map<std::pair<ObjectKey, unsigned>, DepthStencil> m_DepthStencilsByDescriptorHandle;
  std::unordered_map<ObjectKey, std::vector<RenderTarget>> m_RenderTargetsByCommandList;
  std::unordered_map<ObjectKey, DepthStencil> m_DepthStencilByCommandList;

  struct DryRunInfo {
    std::map<unsigned, std::set<unsigned>> DrawsWithTextureByFrame;
  } m_DryRunInfo;

private:
  void OnDraw(ID3D12GraphicsCommandList* commandList, ObjectKey commandListKey);
  void DumpRenderTarget(ID3D12GraphicsCommandList* commandList,
                        RenderTarget& renderTarget,
                        unsigned frame,
                        unsigned commandListDraw,
                        unsigned frameDraw);
  void DumpDepthStencil(ID3D12GraphicsCommandList* commandList,
                        DepthStencil& depthStencil,
                        unsigned frame,
                        unsigned commandListDraw,
                        unsigned frameDraw);
  template <typename Descriptors>
  void CopyDescriptors(Descriptors& descriptors,
                       ObjectKey srcHeapKey,
                       unsigned srcHeapIndex,
                       ObjectKey destHeapKey,
                       unsigned destHeapIndex);
};

} // namespace DirectX
} // namespace gits
