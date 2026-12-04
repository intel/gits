// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "frameLoopAnalysisLayer.h"
#include "frameLoop.h"
#include "messageBus.h"
#include "log.h"

#include <algorithm>

namespace gits {
namespace DirectX {

namespace {

const char* const g_EnhancedBarriers = "enhanced_barriers";
const char* const g_SwapChainChange = "swap_chain_change";
const char* const g_TileMappings = "tile_mappings";
const char* const g_AccelerationStructureUpdate = "as_update";

} // namespace

FrameLoopAnalysisLayer::FrameLoopAnalysisLayer()
    : CommandListWritesLayer("FrameLoopAnalysis"),
      m_Writer(std::make_unique<FrameLoopAnalysisWriter>()) {
  m_Analysis.Frames.push_back({});
  m_Analysis.Frames.back().RecordedFrom = 1;
  m_PlaybackEndSubscription = MessageBus::get().subscribe(
      {PUBLISHER_PLAYER, TOPIC_END}, [this](Topic, const MessagePtr&) { OnPlaybackEnd(); });
}

FrameLoopAnalysisLayer::~FrameLoopAnalysisLayer() {
  MessageBus::get().unsubscribe(m_PlaybackEndSubscription);
}

FrameLoopFrameInfo& FrameLoopAnalysisLayer::CurrentFrame() {
  return m_Analysis.Frames.back();
}

unsigned FrameLoopAnalysisLayer::CurrentFrameNumber() const {
  return static_cast<unsigned>(m_Analysis.Frames.size());
}

void FrameLoopAnalysisLayer::StartCommandList(ObjectKey commandListKey) {
  CommandListInfo& info = m_CommandLists[commandListKey];
  info = {};
  info.RecordedFrame = CurrentFrameNumber();
}

void FrameLoopAnalysisLayer::OnPlaybackEnd() {
  if (m_Finished) {
    return;
  }
  m_Finished = true;
  // The commands after the last frame end do not form a frame.
  m_Analysis.Frames.pop_back();
  m_Writer->Write(m_Analysis);
  m_Writer.reset();
  LOG_INFO << "Frame loop analysis: " << m_Analysis.Frames.size() << " frames written to "
           << stream::GetFrameLoopAnalysisPath().string();
  LOG_INFO << "Frame loop analysis: run again with the same options to loop";
}

void FrameLoopAnalysisLayer::Post(FrameEndCommand& c) {
  if (m_Finished) {
    return;
  }
  m_Analysis.Frames.push_back({});
  CurrentFrame().RecordedFrom = CurrentFrameNumber();
}

void FrameLoopAnalysisLayer::Post(ID3D12CommandQueueExecuteCommandListsCommand& c) {
  if (c.Skip || m_Finished) {
    return;
  }
  FrameLoopFrameInfo& frame = CurrentFrame();
  for (ObjectKey commandListKey : c.m_ppCommandLists.Keys) {
    auto it = m_CommandLists.find(commandListKey);
    if (it == m_CommandLists.end()) {
      // Recorded before anything this layer saw.
      frame.RecordedFrom = 1;
      continue;
    }
    const CommandListInfo& info = it->second;
    frame.Written.insert(info.Written.begin(), info.Written.end());
    frame.Warnings.insert(info.Warnings.begin(), info.Warnings.end());
    frame.Unsupported.insert(info.Unsupported.begin(), info.Unsupported.end());
    frame.RecordedFrom = std::min(frame.RecordedFrom, info.RecordedFrame);
  }
}

void FrameLoopAnalysisLayer::Post(ID3D12GraphicsCommandListResetCommand& c) {
  if (!c.Skip && SUCCEEDED(c.m_Result.Value)) {
    StartCommandList(c.m_Object.Key);
  }
}

void FrameLoopAnalysisLayer::OnCommandListWrite(ObjectKey commandListKey, ObjectKey resourceKey) {
  if (resourceKey) {
    m_CommandLists[commandListKey].Written.insert(resourceKey);
  }
}

void FrameLoopAnalysisLayer::Post(MappedDataMetaCommand& c) {
  if (!c.Skip && c.m_resource.Key) {
    CurrentFrame().Written.insert(c.m_resource.Key);
  }
}

void FrameLoopAnalysisLayer::Post(ID3D12ResourceWriteToSubresourceCommand& c) {
  if (!c.Skip && SUCCEEDED(c.m_Result.Value)) {
    CurrentFrame().Written.insert(c.m_Object.Key);
  }
}

void FrameLoopAnalysisLayer::Post(IDStorageQueueEnqueueRequestCommand& c) {
  if (!c.Skip && c.m_request.ResourceKey && !m_Finished) {
    CurrentFrame().Written.insert(c.m_request.ResourceKey);
  }
}

void FrameLoopAnalysisLayer::Post(IDStorageQueue3EnqueueRequestsCommand& c) {
  if (c.Skip || m_Finished) {
    return;
  }
  for (ObjectKey resourceKey : c.m_requests.ResourceKeys) {
    if (resourceKey) {
      CurrentFrame().Written.insert(resourceKey);
    }
  }
}

void FrameLoopAnalysisLayer::Post(ID3D12GraphicsCommandList7BarrierCommand& c) {
  if (!c.Skip) {
    m_CommandLists[c.m_Object.Key].Unsupported.insert(g_EnhancedBarriers);
  }
}

void FrameLoopAnalysisLayer::Post(ID3D12GraphicsCommandList11WaitBarrierCommand& c) {
  if (!c.Skip) {
    m_CommandLists[c.m_Object.Key].Unsupported.insert(g_EnhancedBarriers);
  }
}

void FrameLoopAnalysisLayer::Post(ID3D12GraphicsCommandList11SignalBarrierCommand& c) {
  if (!c.Skip) {
    m_CommandLists[c.m_Object.Key].Unsupported.insert(g_EnhancedBarriers);
  }
}

void FrameLoopAnalysisLayer::Post(
    ID3D12GraphicsCommandList4BuildRaytracingAccelerationStructureCommand& c) {
  if (!c.Skip && c.m_pDesc.Value &&
      (c.m_pDesc.Value->Inputs.Flags &
       D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE)) {
    m_CommandLists[c.m_Object.Key].Warnings.insert(g_AccelerationStructureUpdate);
  }
}

void FrameLoopAnalysisLayer::Post(ID3D12CommandQueueUpdateTileMappingsCommand& c) {
  if (!c.Skip) {
    CurrentFrame().Unsupported.insert(g_TileMappings);
  }
}

void FrameLoopAnalysisLayer::Post(ID3D12CommandQueueCopyTileMappingsCommand& c) {
  if (!c.Skip) {
    CurrentFrame().Unsupported.insert(g_TileMappings);
  }
}

void FrameLoopAnalysisLayer::Post(IUnknownReleaseCommand& c) {
  if (!c.Skip && c.m_Result.Value == 0) {
    m_CommandLists.erase(c.m_Object.Key);
  }
}

template <typename Command>
void FrameLoopAnalysisLayer::OnSwapChainChange(Command& c) {
  if (!c.Skip && SUCCEEDED(c.m_Result.Value) && !m_Finished) {
    CurrentFrame().Unsupported.insert(g_SwapChainChange);
  }
}

void FrameLoopAnalysisLayer::Post(ID3D12DeviceCreateCommandListCommand& c) {
  if (!c.Skip && SUCCEEDED(c.m_Result.Value)) {
    StartCommandList(c.m_ppCommandList.Key);
  }
}

void FrameLoopAnalysisLayer::Post(ID3D12Device4CreateCommandList1Command& c) {
  if (!c.Skip && SUCCEEDED(c.m_Result.Value)) {
    StartCommandList(c.m_ppCommandList.Key);
  }
}

void FrameLoopAnalysisLayer::Post(IDXGIFactoryCreateSwapChainCommand& c) {
  OnSwapChainChange(c);
}

void FrameLoopAnalysisLayer::Post(IDXGIFactory2CreateSwapChainForHwndCommand& c) {
  OnSwapChainChange(c);
}

void FrameLoopAnalysisLayer::Post(IDXGIFactory2CreateSwapChainForCoreWindowCommand& c) {
  OnSwapChainChange(c);
}

void FrameLoopAnalysisLayer::Post(IDXGIFactory2CreateSwapChainForCompositionCommand& c) {
  OnSwapChainChange(c);
}

void FrameLoopAnalysisLayer::Post(IDXGISwapChainResizeBuffersCommand& c) {
  OnSwapChainChange(c);
}

void FrameLoopAnalysisLayer::Post(IDXGISwapChain3ResizeBuffers1Command& c) {
  OnSwapChainChange(c);
}

} // namespace DirectX
} // namespace gits
