// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandListWritesLayer.h"
#include "frameLoopAnalysisFile.h"

#include <memory>
#include <unordered_map>

namespace gits {
namespace DirectX {

// Records, for every frame of a normally played stream, what the frame loop needs to know to loop
// a range containing it, and writes it to the frame loop analysis file at the end of playback.
//
// Frame N holds the commands after the frame end of frame N - 1, up to and including the frame
// end of frame N. What is recorded into a command list belongs to the frame in which the list is
// executed. CPU writes, DirectStorage requests and swap chain changes belong to the frame in which
// they are called.
class FrameLoopAnalysisLayer : public CommandListWritesLayer {
public:
  FrameLoopAnalysisLayer();
  ~FrameLoopAnalysisLayer() override;
  FrameLoopAnalysisLayer(const FrameLoopAnalysisLayer&) = delete;
  FrameLoopAnalysisLayer& operator=(const FrameLoopAnalysisLayer&) = delete;

  void Post(FrameEndCommand& c) override;
  void Post(ID3D12CommandQueueExecuteCommandListsCommand& c) override;
  void Post(ID3D12GraphicsCommandListResetCommand& c) override;
  void Post(MappedDataMetaCommand& c) override;
  void Post(ID3D12ResourceWriteToSubresourceCommand& c) override;
  void Post(IDStorageQueueEnqueueRequestCommand& c) override;
  void Post(IDStorageQueue3EnqueueRequestsCommand& c) override;
  void Post(ID3D12GraphicsCommandList7BarrierCommand& c) override;
  void Post(ID3D12GraphicsCommandList11WaitBarrierCommand& c) override;
  void Post(ID3D12GraphicsCommandList11SignalBarrierCommand& c) override;
  void Post(ID3D12GraphicsCommandList4BuildRaytracingAccelerationStructureCommand& c) override;
  void Post(ID3D12CommandQueueUpdateTileMappingsCommand& c) override;
  void Post(ID3D12CommandQueueCopyTileMappingsCommand& c) override;
  void Post(IUnknownReleaseCommand& c) override;

  void Post(ID3D12DeviceCreateCommandListCommand& c) override;
  void Post(ID3D12Device4CreateCommandList1Command& c) override;
  void Post(IDXGIFactoryCreateSwapChainCommand& c) override;
  void Post(IDXGIFactory2CreateSwapChainForHwndCommand& c) override;
  void Post(IDXGIFactory2CreateSwapChainForCoreWindowCommand& c) override;
  void Post(IDXGIFactory2CreateSwapChainForCompositionCommand& c) override;
  void Post(IDXGISwapChainResizeBuffersCommand& c) override;
  void Post(IDXGISwapChain3ResizeBuffers1Command& c) override;

protected:
  void OnCommandListWrite(ObjectKey commandListKey, ObjectKey resourceKey) override;

private:
  // What is recorded into a command list since its last reset.
  struct CommandListInfo {
    std::set<ObjectKey> Written;
    std::set<std::string> Warnings;
    std::set<std::string> Unsupported;
    // Frame of the last reset or creation; frame 1 if neither was seen.
    unsigned RecordedFrame{1};
  };

  FrameLoopFrameInfo& CurrentFrame();
  unsigned CurrentFrameNumber() const;
  void StartCommandList(ObjectKey commandListKey);
  template <typename Command>
  void OnSwapChainChange(Command& c);
  void OnPlaybackEnd();

private:
  std::unique_ptr<FrameLoopAnalysisWriter> m_Writer;
  FrameLoopAnalysis m_Analysis;
  std::unordered_map<ObjectKey, CommandListInfo> m_CommandLists;
  unsigned m_PlaybackEndSubscription{};
  bool m_Finished{};
};

} // namespace DirectX
} // namespace gits
