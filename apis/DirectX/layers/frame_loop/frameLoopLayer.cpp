// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "frameLoopLayer.h"
#include "resourceSizeUtils.h"
#include "messageBus.h"
#include "log.h"

#include <algorithm>
#include <cstdlib>
#include <iomanip>
#include <sstream>
#include <string>

namespace gits {
namespace DirectX {

using Microsoft::WRL::ComPtr;

namespace {

[[noreturn]] void Fail(const std::string& message) {
  LOG_ERROR << "Frame loop: " << message;
  exit(EXIT_FAILURE);
}

void Check(HRESULT hr, const std::string& what) {
  if (FAILED(hr)) {
    std::ostringstream stream;
    stream << what << " failed (HRESULT 0x" << std::hex << std::setw(8) << std::setfill('0')
           << static_cast<unsigned>(hr) << ")";
    Fail(stream.str());
  }
}

std::string ToMegabytes(UINT64 size) {
  std::ostringstream stream;
  stream << std::fixed << std::setprecision(1) << size / (1024.0 * 1024.0) << " MB";
  return stream.str();
}

std::string DescribeResource(ObjectKey key, const D3D12_RESOURCE_DESC& desc) {
  std::ostringstream stream;
  stream << "resource O" << key << " (";
  if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER) {
    stream << "buffer, " << desc.Width << " bytes";
  } else {
    stream << "texture, dimension " << desc.Dimension << ", " << desc.Width << "x" << desc.Height
           << "x" << desc.DepthOrArraySize << ", " << desc.MipLevels << " mips, format "
           << desc.Format << ", flags 0x" << std::hex << desc.Flags;
  }
  stream << ")";
  return stream.str();
}

const char* DescribeUnsupported(const std::string& name) {
  if (name == "swap_chain_change") {
    return "it creates a swap chain or resizes its buffers";
  } else if (name == "enhanced_barriers") {
    return "it uses enhanced barriers";
  } else if (name == "tile_mappings") {
    return "it changes tile mappings";
  }
  return "it does something the frame loop cannot restore";
}

bool IsLoopable(const FrameLoopAnalysis& analysis, unsigned startFrame, unsigned endFrame) {
  for (unsigned frame = startFrame; frame <= endFrame; ++frame) {
    const FrameLoopFrameInfo& info = analysis.Frames[frame - 1];
    if (!info.Unsupported.empty()) {
      return false;
    }
  }
  return true;
}

// Ranges with the same end frame and the closest start frames that can be looped.
std::string SuggestRanges(const FrameLoopAnalysis& analysis, const stream::FrameLoopRange& range) {
  std::vector<std::string> ranges;
  auto toString = [&](unsigned startFrame) {
    return startFrame == range.EndFrame
               ? std::to_string(startFrame)
               : std::to_string(startFrame) + "-" + std::to_string(range.EndFrame);
  };
  for (unsigned startFrame = range.StartFrame - 1; startFrame >= 2; --startFrame) {
    if (IsLoopable(analysis, startFrame, range.EndFrame)) {
      ranges.push_back(toString(startFrame));
      break;
    }
  }
  for (unsigned startFrame = range.StartFrame + 1; startFrame <= range.EndFrame; ++startFrame) {
    if (IsLoopable(analysis, startFrame, range.EndFrame)) {
      ranges.push_back(toString(startFrame));
      break;
    }
  }
  if (ranges.empty()) {
    return "";
  }
  return " Ranges with the same end that can be looped: " +
         (ranges.size() == 1 ? ranges[0] : ranges[0] + " or " + ranges[1]) + ".";
}

bool IsWriteState(D3D12_RESOURCE_STATES state) {
  return state & (D3D12_RESOURCE_STATE_RENDER_TARGET | D3D12_RESOURCE_STATE_UNORDERED_ACCESS |
                  D3D12_RESOURCE_STATE_DEPTH_WRITE | D3D12_RESOURCE_STATE_COPY_DEST |
                  D3D12_RESOURCE_STATE_RESOLVE_DEST | D3D12_RESOURCE_STATE_STREAM_OUT);
}

D3D12_RESOURCE_BARRIER MakeTransition(ID3D12Resource* resource,
                                      UINT subresource,
                                      D3D12_RESOURCE_STATES before,
                                      D3D12_RESOURCE_STATES after) {
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
  barrier.Transition.pResource = resource;
  barrier.Transition.Subresource = subresource;
  barrier.Transition.StateBefore = before;
  barrier.Transition.StateAfter = after;
  return barrier;
}

} // namespace

FrameLoopLayer::FrameLoopLayer()
    : CommandListWritesLayer("FrameLoop"), m_Iterations(stream::GetFrameLoopIterations()) {
  ValidateRange();

  auto subscribe = [this](TopicId topic, auto handler) {
    m_Subscriptions.push_back(MessageBus::get().subscribe(
        {PUBLISHER_PLAYER, topic}, [handler](Topic, const MessagePtr& message) {
          handler(*static_cast<FrameLoopMessage*>(message.get()));
        }));
  };
  subscribe(TOPIC_FRAME_LOOP_BEGIN, [this](FrameLoopMessage&) { OnLoopBegin(); });
  subscribe(TOPIC_FRAME_LOOP_REWIND, [this](FrameLoopMessage& message) { OnLoopRewind(message); });
  subscribe(TOPIC_FRAME_LOOP_END, [this](FrameLoopMessage&) { OnLoopEnd(); });
}

FrameLoopLayer::~FrameLoopLayer() {
  for (unsigned subscription : m_Subscriptions) {
    MessageBus::get().unsubscribe(subscription);
  }
}

void FrameLoopLayer::ValidateRange() {
  m_Range = stream::GetFrameLoopRange();
  m_Analysis = ReadFrameLoopAnalysis();
  const std::string analysisPath = stream::GetFrameLoopAnalysisPath().string();

  if (m_Range.EndFrame > m_Analysis.Frames.size()) {
    Fail("the loop range " + std::to_string(m_Range.StartFrame) + "-" +
         std::to_string(m_Range.EndFrame) + " ends after the " +
         std::to_string(m_Analysis.Frames.size()) + " frames analyzed in " + analysisPath +
         ". Choose a range within them, or delete the file and analyze the whole stream.");
  }

  bool loopable = true;
  std::map<std::string, std::vector<unsigned>> warnings;
  // The command lists the range executes may have been recorded before it. The frame before the
  // range is always kept, since command lists open when the range starts were reset in it or
  // before.
  unsigned captureStartFrame = m_Range.StartFrame - 1;
  for (unsigned frame = m_Range.StartFrame; frame <= m_Range.EndFrame; ++frame) {
    const FrameLoopFrameInfo& info = m_Analysis.Frames[frame - 1];
    for (const std::string& unsupported : info.Unsupported) {
      LOG_ERROR << "Frame loop: frame " << frame << ": " << unsupported << ", "
                << DescribeUnsupported(unsupported);
      loopable = false;
    }
    captureStartFrame = std::min(captureStartFrame, info.RecordedFrom);
    for (const std::string& warning : info.Warnings) {
      warnings[warning].push_back(frame);
    }
  }
  if (!loopable) {
    Fail("frames " + std::to_string(m_Range.StartFrame) + "-" + std::to_string(m_Range.EndFrame) +
         " cannot be looped. Choose a range without the cases above (see " + analysisPath + ")." +
         SuggestRanges(m_Analysis, m_Range));
  }
  m_CommandListRecordings.StartCapture(captureStartFrame);
  for (const auto& [warning, frames] : warnings) {
    std::ostringstream frameList;
    for (unsigned frame : frames) {
      frameList << (frameList.tellp() ? ", " : "") << frame;
    }
    if (warning == "as_update") {
      LOG_WARNING << "Frame loop: acceleration structures are updated in place in frame(s) "
                  << frameList.str()
                  << ". Their contents are not restored, so every iteration starts from the "
                     "previous one's result and iterations may differ.";
    } else {
      LOG_WARNING << "Frame loop: " << warning << " in frame(s) " << frameList.str();
    }
  }
}

template <typename Command>
void FrameLoopLayer::AddResource(Command& c,
                                 ResourceKind kind,
                                 D3D12_RESOURCE_STATES initialState,
                                 bool initialLayout) {
  if (c.Skip || FAILED(c.m_Result.Value) || !c.m_ppvResource.Value || !*c.m_ppvResource.Value) {
    return;
  }
  auto* resource = static_cast<ID3D12Resource*>(*c.m_ppvResource.Value);
  ResourceInfo& info = m_Resources[c.m_ppvResource.Key];
  info = {};
  info.Resource = resource;
  info.Desc = resource->GetDesc();
  info.Kind = kind;
  info.AccelerationStructure =
      (!initialLayout && initialState == D3D12_RESOURCE_STATE_RAYTRACING_ACCELERATION_STRUCTURE) ||
      (info.Desc.Flags & D3D12_RESOURCE_FLAG_RAYTRACING_ACCELERATION_STRUCTURE);
  info.TracksStates = info.Desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER &&
                      !(info.Desc.Flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS);
  if (info.TracksStates) {
    info.States.assign(GetSubresourcesCount(resource),
                       initialLayout ? D3D12_RESOURCE_STATE_COMMON : initialState);
    info.EnhancedState = initialLayout;
  }
  m_ResourceUsage.AddResource(c.m_ppvResource.Key);
}

void FrameLoopLayer::Post(ID3D12DeviceCreateCommittedResourceCommand& c) {
  AddResource(c, ResourceKind::Committed, c.m_InitialResourceState.Value);
}

void FrameLoopLayer::Post(ID3D12Device4CreateCommittedResource1Command& c) {
  AddResource(c, ResourceKind::Committed, c.m_InitialResourceState.Value);
}

void FrameLoopLayer::Post(ID3D12Device8CreateCommittedResource2Command& c) {
  AddResource(c, ResourceKind::Committed, c.m_InitialResourceState.Value);
}

void FrameLoopLayer::Post(ID3D12Device10CreateCommittedResource3Command& c) {
  AddResource(c, ResourceKind::Committed, D3D12_RESOURCE_STATE_COMMON, true);
}

void FrameLoopLayer::Post(ID3D12Device16CreateCommittedResource4Command& c) {
  AddResource(c, ResourceKind::Committed, D3D12_RESOURCE_STATE_COMMON, true);
}

void FrameLoopLayer::Post(ID3D12DeviceCreatePlacedResourceCommand& c) {
  AddResource(c, ResourceKind::Placed, c.m_InitialState.Value);
}

void FrameLoopLayer::Post(ID3D12Device8CreatePlacedResource1Command& c) {
  AddResource(c, ResourceKind::Placed, c.m_InitialState.Value);
}

void FrameLoopLayer::Post(ID3D12Device10CreatePlacedResource2Command& c) {
  AddResource(c, ResourceKind::Placed, D3D12_RESOURCE_STATE_COMMON, true);
}

void FrameLoopLayer::Post(ID3D12Device16CreatePlacedResource3Command& c) {
  AddResource(c, ResourceKind::Placed, D3D12_RESOURCE_STATE_COMMON, true);
}

void FrameLoopLayer::Post(ID3D12DeviceCreateReservedResourceCommand& c) {
  AddResource(c, ResourceKind::Reserved, c.m_InitialState.Value);
}

void FrameLoopLayer::Post(ID3D12Device4CreateReservedResource1Command& c) {
  AddResource(c, ResourceKind::Reserved, c.m_InitialState.Value);
}

void FrameLoopLayer::Post(ID3D12Device10CreateReservedResource2Command& c) {
  AddResource(c, ResourceKind::Reserved, D3D12_RESOURCE_STATE_COMMON, true);
}

void FrameLoopLayer::Post(INTC_D3D12_CreateCommittedResourceCommand& c) {
  AddResource(c, ResourceKind::Committed, c.m_InitialResourceState.Value);
}

void FrameLoopLayer::Post(INTC_D3D12_CreatePlacedResourceCommand& c) {
  AddResource(c, ResourceKind::Placed, c.m_InitialState.Value);
}

void FrameLoopLayer::Post(INTC_D3D12_CreateReservedResourceCommand& c) {
  AddResource(c, ResourceKind::Reserved, c.m_InitialState.Value);
}

void FrameLoopLayer::Post(IDXGISwapChainGetBufferCommand& c) {
  if (c.Skip || FAILED(c.m_Result.Value) || !c.m_ppSurface.Value || !*c.m_ppSurface.Value ||
      m_Resources.count(c.m_ppSurface.Key)) {
    return;
  }
  auto* resource = static_cast<ID3D12Resource*>(*c.m_ppSurface.Value);
  ResourceInfo& info = m_Resources[c.m_ppSurface.Key];
  info.Resource = resource;
  info.Desc = resource->GetDesc();
  info.Kind = ResourceKind::BackBuffer;
  info.TracksStates = true;
  info.States.assign(GetSubresourcesCount(resource), D3D12_RESOURCE_STATE_PRESENT);
  m_ResourceUsage.AddResource(c.m_ppSurface.Key);
}

void FrameLoopLayer::Pre(IUnknownAddRefCommand& c) {
  if (!c.Skip && m_LoopActive) {
    if (IUnknown* identity = GetIdentity(c.m_Object.Key, c.m_Object.Value)) {
      OnReferenced(identity, 0);
    }
  }
}

void FrameLoopLayer::Pre(IUnknownReleaseCommand& c) {
  // Before the player runs the release, the result is the one recorded in the stream.
  m_StreamReleaseResult = c.m_Result.Value;
  if (c.Skip || !m_LoopActive) {
    return;
  }
  // The interface is null if it is still compiled in a background thread.
  if (IUnknown* identity = GetIdentity(c.m_Object.Key, c.m_Object.Value)) {
    OnReferenced(identity, 0);
  }
  // An object that exists when the range starts must exist when it starts again, and the objects
  // the range creates are replaced when it creates them again.
  if (m_StreamReleaseResult == 0 && !m_LastIteration) {
    c.Skip = true;
  }
}

void FrameLoopLayer::Post(IUnknownReleaseCommand& c) {
  if (c.Skip || (m_StreamReleaseResult != 0 && c.m_Result.Value != 0)) {
    return;
  }
  ObjectKey key = c.m_Object.Key;
  ForgetIdentity(GetIdentity(key));
  if (m_Resources.erase(key)) {
    m_ResourceUsage.DestroyResource(key);
  }
  m_CommandLists.erase(key);
  m_OpenCommandLists.erase(key);
  m_Queues.erase(key);
  m_Fences.erase(key);
  m_SwapChains.erase(key);
  m_DirectStorageQueues.erase(key);
  m_LoopStartFenceValues.erase(key);
  m_LoopStartBackBufferIndices.erase(key);
  m_LoopStartStates.erase(key);
}

void FrameLoopLayer::StartCommandList(ObjectKey key) {
  if (m_LoopActive && m_FirstIteration) {
    // The next iteration executes the bundle before the range records it again, so it must be
    // recorded again as it was before the range.
    if (m_BundlesExecutedFromBeforeRange.count(key)) {
      OnRecordingBeforeRange(key);
    }
    m_CommandListsResetInRange.insert(key);
  }
  m_CommandLists[key] = {};
  m_ResourceUsage.CommandListReset(key);
}

void FrameLoopLayer::Post(ID3D12DeviceCreateCommandListCommand& c) {
  if (!c.Skip && SUCCEEDED(c.m_Result.Value)) {
    StartCommandList(c.m_ppCommandList.Key);
    if (c.m_ppCommandList.Value) {
      OnCommandListOpened(c.m_ppCommandList.Key, *c.m_ppCommandList.Value);
    }
  }
}

void FrameLoopLayer::Post(ID3D12Device4CreateCommandList1Command& c) {
  // CreateCommandList1 creates the command list closed.
  if (!c.Skip && SUCCEEDED(c.m_Result.Value)) {
    StartCommandList(c.m_ppCommandList.Key);
  }
}

void FrameLoopLayer::Post(ID3D12GraphicsCommandListResetCommand& c) {
  if (!c.Skip && SUCCEEDED(c.m_Result.Value)) {
    StartCommandList(c.m_Object.Key);
    OnCommandListOpened(c.m_Object.Key, c.m_Object.Value);
  }
}

void FrameLoopLayer::Post(ID3D12GraphicsCommandListCloseCommand& c) {
  if (c.Skip) {
    return;
  }
  m_OpenCommandLists.erase(c.m_Object.Key);
  // The range continues a recording started before it. Without recording the start again, the
  // next iteration would record into a closed command list.
  if (m_LoopActive && m_FirstIteration && m_LoopStartOpenCommandLists.count(c.m_Object.Key) &&
      !m_CommandListsResetInRange.count(c.m_Object.Key)) {
    OnRecordingBeforeRange(c.m_Object.Key);
  }
}

void FrameLoopLayer::OnRecordingBeforeRange(ObjectKey commandListKey) {
  if (!m_CommandListRecordings.HasRecording(commandListKey)) {
    Fail("command list O" + std::to_string(commandListKey) +
         ", recorded before the loop range and used in it, cannot be recorded again: its "
         "recording started before the frames kept for it or uses a command that cannot be "
         "kept");
  }
  m_CommandListsRecordedAgain.insert(commandListKey);
}

void FrameLoopLayer::OnCommandListOpened(ObjectKey key, void* commandList) {
  if (commandList) {
    m_OpenCommandLists[key] = static_cast<ID3D12GraphicsCommandList*>(commandList);
  }
}

void FrameLoopLayer::CloseCommandListsOpenedInRange() {
  // The range opens them again; an open command list cannot be reset.
  for (auto it = m_OpenCommandLists.begin(); it != m_OpenCommandLists.end();) {
    if (m_LoopStartOpenCommandLists.count(it->first)) {
      ++it;
      continue;
    }
    Check(it->second->Close(),
          "closing command list O" + std::to_string(it->first) + " left open by the loop range");
    it = m_OpenCommandLists.erase(it);
  }
}

void FrameLoopLayer::RecordCommandListsAgain(FrameLoopMessage& message) {
  if (m_CommandListsRecordedAgain.empty()) {
    return;
  }
  // A command list must be closed to be reset.
  for (ObjectKey key : m_CommandListsRecordedAgain) {
    auto it = m_OpenCommandLists.find(key);
    if (it != m_OpenCommandLists.end()) {
      Check(it->second->Close(), "closing command list O" + std::to_string(key));
      m_OpenCommandLists.erase(it);
    }
  }
  std::vector<const stream::CommandSerializer*> commands =
      m_CommandListRecordings.GetCommands(m_CommandListsRecordedAgain);
  if (!m_ReportedCommandListsRecordedAgain) {
    m_ReportedCommandListsRecordedAgain = true;
    LOG_INFO << "Frame loop: " << m_CommandListsRecordedAgain.size()
             << " command list(s) recorded before the range and used in it are recorded again ("
             << commands.size() << " commands) before every repeated iteration";
  }
  for (const stream::CommandSerializer* command : commands) {
    message.CommandsToRun.push_back(
        {command->Id(), std::vector<char>(command->Data(), command->Data() + command->Size())});
  }
}

void FrameLoopLayer::ShiftFrameId(uint32_t& frameId) {
  // The shift stays applied after the loop, so the ids keep increasing.
  if (m_LoopActive && m_FirstIteration) {
    m_FirstFrameId = std::min(m_FirstFrameId, frameId);
    m_LastFrameId = std::max(m_LastFrameId, frameId);
  }
  frameId += m_FrameIdOffset;
}

void FrameLoopLayer::Pre(xellSleepCommand& c) {
  ShiftFrameId(c.m_frame_id.Value);
}

void FrameLoopLayer::Pre(xellAddMarkerDataCommand& c) {
  if (c.Skip) {
    return;
  }
  // The markers of a frame id span several frames. In repeated iterations, and after them, the
  // markers of the ids whose simulation started before the range would be incomplete, so they
  // are dropped.
  const uint32_t frameId = c.m_frame_id.Value;
  if (m_LoopActive && m_FirstIteration) {
    m_XellFramesInRange.insert(frameId);
    if (c.m_marker.Value == XELL_SIMULATION_START) {
      m_XellFramesStartedInRange.insert(frameId);
    }
  } else if (m_FrameIdOffset && m_XellFramesInRange.count(frameId) &&
             !m_XellFramesStartedInRange.count(frameId)) {
    c.Skip = true;
    return;
  }
  ShiftFrameId(c.m_frame_id.Value);
}

void FrameLoopLayer::Pre(xefgSwapChainSetPresentIdCommand& c) {
  ShiftFrameId(c.m_presentId.Value);
}

void FrameLoopLayer::Pre(xefgSwapChainTagFrameConstantsCommand& c) {
  ShiftFrameId(c.m_presentId.Value);
}

void FrameLoopLayer::Pre(xefgSwapChainD3D12TagFrameResourceCommand& c) {
  ShiftFrameId(c.m_presentId.Value);
}

void FrameLoopLayer::OnCommandListWrite(ObjectKey commandListKey, ObjectKey resourceKey) {
  if (resourceKey) {
    m_ResourceUsage.CommandListResourceUsage(commandListKey, resourceKey);
  }
}

void FrameLoopLayer::Post(ID3D12GraphicsCommandListResourceBarrierCommand& c) {
  if (c.Skip) {
    return;
  }
  CommandListInfo& commandList = m_CommandLists[c.m_Object.Key];
  for (unsigned i = 0; i < c.m_NumBarriers.Value; ++i) {
    const D3D12_RESOURCE_BARRIER& barrier = c.m_pBarriers.Value[i];
    ObjectKey resourceKey = c.m_pBarriers.ResourceKeys[i];
    if (barrier.Type != D3D12_RESOURCE_BARRIER_TYPE_TRANSITION || !resourceKey) {
      continue;
    }
    if (IsWriteState(barrier.Transition.StateAfter)) {
      m_ResourceUsage.CommandListResourceUsage(c.m_Object.Key, resourceKey);
    }
    // A split barrier changes the state when it ends.
    if (!(barrier.Flags & D3D12_RESOURCE_BARRIER_FLAG_BEGIN_ONLY)) {
      commandList.Transitions.push_back(
          {resourceKey, barrier.Transition.Subresource, barrier.Transition.StateAfter});
    }
  }
}

void FrameLoopLayer::OnEnhancedBarriers(ObjectKey commandListKey,
                                        const D3D12_BARRIER_GROUPs_Argument& groups) {
  CommandListInfo& commandList = m_CommandLists[commandListKey];
  unsigned keyIndex = 0;
  for (unsigned i = 0; i < groups.Size; ++i) {
    const D3D12_BARRIER_GROUP& group = groups.Value[i];
    if (group.Type == D3D12_BARRIER_TYPE_TEXTURE) {
      for (unsigned j = 0; j < group.NumBarriers; ++j) {
        commandList.EnhancedBarrierResources.insert(groups.ObjectKeys[keyIndex + j]);
      }
    }
    if (group.Type != D3D12_BARRIER_TYPE_GLOBAL) {
      keyIndex += group.NumBarriers;
    }
  }
}

void FrameLoopLayer::Post(ID3D12GraphicsCommandList7BarrierCommand& c) {
  if (!c.Skip) {
    OnEnhancedBarriers(c.m_Object.Key, c.m_pBarrierGroups);
  }
}

void FrameLoopLayer::Post(ID3D12GraphicsCommandList11WaitBarrierCommand& c) {
  if (!c.Skip) {
    OnEnhancedBarriers(c.m_Object.Key, c.m_pBarrierGroups);
  }
}

void FrameLoopLayer::Post(ID3D12GraphicsCommandList11SignalBarrierCommand& c) {
  if (!c.Skip) {
    OnEnhancedBarriers(c.m_Object.Key, c.m_pBarrierGroups);
  }
}

void FrameLoopLayer::Post(ID3D12GraphicsCommandListExecuteBundleCommand& c) {
  if (!c.Skip && c.m_pCommandList.Key) {
    m_CommandLists[c.m_Object.Key].Bundles.insert(c.m_pCommandList.Key);
  }
}

void FrameLoopLayer::AddQueue(ObjectKey key, ID3D12CommandQueue* queue) {
  if (queue) {
    m_Queues[key] = queue;
  }
}

void FrameLoopLayer::Post(ID3D12CommandQueueExecuteCommandListsCommand& c) {
  if (c.Skip || !c.m_Object.Value) {
    return;
  }
  AddQueue(c.m_Object.Key, c.m_Object.Value);
  // Resources accessed on a copy queue decay to the common state when the execution completes.
  const bool copyQueue = c.m_Object.Value->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_COPY;

  for (ObjectKey commandListKey : c.m_ppCommandLists.Keys) {
    if (m_LoopActive && m_FirstIteration && !m_CommandListsResetInRange.count(commandListKey)) {
      OnRecordingBeforeRange(commandListKey);
    }
    auto itCommandList = m_CommandLists.find(commandListKey);
    if (itCommandList == m_CommandLists.end()) {
      continue;
    }
    const CommandListInfo& commandList = itCommandList->second;
    if (m_LoopActive && m_FirstIteration) {
      for (ObjectKey bundleKey : commandList.Bundles) {
        if (!m_CommandListsResetInRange.count(bundleKey)) {
          m_BundlesExecutedFromBeforeRange.insert(bundleKey);
        }
      }
    }
    for (const Transition& transition : commandList.Transitions) {
      auto it = m_Resources.find(transition.ResourceKey);
      if (it == m_Resources.end() || !it->second.TracksStates) {
        continue;
      }
      ResourceInfo& info = it->second;
      const D3D12_RESOURCE_STATES state =
          copyQueue ? D3D12_RESOURCE_STATE_COMMON : transition.After;
      if (transition.Subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
        info.States.assign(info.States.size(), state);
      } else if (transition.Subresource < info.States.size()) {
        info.States[transition.Subresource] = state;
      }
      info.EnhancedState = false;
    }
    for (ObjectKey resourceKey : commandList.EnhancedBarrierResources) {
      auto it = m_Resources.find(resourceKey);
      if (it != m_Resources.end() && it->second.TracksStates) {
        it->second.EnhancedState = true;
      }
    }
  }
  m_ResourceUsage.ExecuteCommandLists(c.Key, c.m_Object.Key, c.m_ppCommandLists.Keys);
}

void FrameLoopLayer::Post(ID3D12CommandQueueSignalCommand& c) {
  if (c.Skip || FAILED(c.m_Result.Value)) {
    return;
  }
  AddQueue(c.m_Object.Key, c.m_Object.Value);
  m_ResourceUsage.CommandQueueSignal(c.Key, c.m_Object.Key, c.m_pFence.Key, c.m_Value.Value);
}

void FrameLoopLayer::Post(ID3D12CommandQueueWaitCommand& c) {
  if (c.Skip || FAILED(c.m_Result.Value)) {
    return;
  }
  AddQueue(c.m_Object.Key, c.m_Object.Value);
  m_ResourceUsage.CommandQueueWait(c.Key, c.m_Object.Key, c.m_pFence.Key, c.m_Value.Value);
}

void FrameLoopLayer::Post(ID3D12DeviceCreateFenceCommand& c) {
  if (c.Skip || FAILED(c.m_Result.Value) || !c.m_ppFence.Value || !*c.m_ppFence.Value) {
    return;
  }
  m_Fences[c.m_ppFence.Key] = static_cast<ID3D12Fence*>(*c.m_ppFence.Value);
  m_ResourceUsage.FenceSignal(c.Key, c.m_ppFence.Key, c.m_InitialValue.Value);
}

void FrameLoopLayer::Post(ID3D12FenceSignalCommand& c) {
  if (c.Skip || FAILED(c.m_Result.Value)) {
    return;
  }
  m_ResourceUsage.FenceSignal(c.Key, c.m_Object.Key, c.m_Value.Value);
}

void FrameLoopLayer::Post(ID3D12Device3EnqueueMakeResidentCommand& c) {
  if (c.Skip || FAILED(c.m_Result.Value)) {
    return;
  }
  m_ResourceUsage.FenceSignal(c.Key, c.m_pFenceToSignal.Key, c.m_FenceValueToSignal.Value);
}

void FrameLoopLayer::Post(IDStorageQueueEnqueueRequestCommand& c) {
  if (!c.Skip && c.m_Object.Value) {
    m_DirectStorageQueues[c.m_Object.Key] = c.m_Object.Value;
  }
}

void FrameLoopLayer::Post(IDStorageQueue3EnqueueRequestsCommand& c) {
  if (c.Skip) {
    return;
  }
  if (c.m_Object.Value) {
    m_DirectStorageQueues[c.m_Object.Key] = c.m_Object.Value;
  }
  m_ResourceUsage.DirectStorageQueueWait(c.Key, c.m_Object.Key, c.m_fence.Key, c.m_value.Value);
}

void FrameLoopLayer::Post(IDStorageQueueEnqueueSignalCommand& c) {
  if (c.Skip) {
    return;
  }
  m_ResourceUsage.DirectStorageQueueSignal(c.Key, c.m_Object.Key, c.m_fence.Key, c.m_value.Value);
}

void FrameLoopLayer::Post(IDStorageQueueSubmitCommand& c) {
  if (c.Skip) {
    return;
  }
  m_ResourceUsage.DirectStorageQueueSubmit(c.m_Object.Key);
}

void FrameLoopLayer::OnPresent(ObjectKey swapChainKey, IDXGISwapChain* swapChain, UINT flags) {
  if (!swapChain || (flags & DXGI_PRESENT_TEST)) {
    return;
  }
  m_SwapChains[swapChainKey] = swapChain;
  if (m_LoopActive) {
    m_PresentedSwapChains.insert(swapChainKey);
  }
}

void FrameLoopLayer::Post(IDXGISwapChainPresentCommand& c) {
  if (!c.Skip) {
    OnPresent(c.m_Object.Key, c.m_Object.Value, c.m_Flags.Value);
  }
}

void FrameLoopLayer::Post(IDXGISwapChain1Present1Command& c) {
  if (!c.Skip) {
    OnPresent(c.m_Object.Key, c.m_Object.Value, c.m_PresentFlags.Value);
  }
}

void FrameLoopLayer::OnLoopBegin() {
  WaitForGpuIdle();

  m_LoopStartFenceValues.clear();
  for (auto& [key, fence] : m_Fences) {
    m_LoopStartFenceValues[key] = fence->GetCompletedValue();
  }

  m_LoopStartBackBufferIndices.clear();
  for (auto& [key, swapChain] : m_SwapChains) {
    ComPtr<IDXGISwapChain3> swapChain3;
    Check(swapChain->QueryInterface(IID_PPV_ARGS(&swapChain3)),
          "IDXGISwapChain3 query for swap chain O" + std::to_string(key));
    m_LoopStartBackBufferIndices[key] = swapChain3->GetCurrentBackBufferIndex();
  }
  m_PresentedSwapChains.clear();

  SaveResourceStates();
  BuildWriteSet();
  CreateBackups();
  BackUpContents();
  SaveReferenceCounts();
  m_KeysCreatedInLoop.clear();
  m_CommandListRecordings.StopCapture();
  m_BundlesExecutedFromBeforeRange.clear();
  m_LoopStartOpenCommandLists.clear();
  for (auto& [key, commandList] : m_OpenCommandLists) {
    m_LoopStartOpenCommandLists.insert(key);
  }
  m_FirstIteration = true;
  m_LastIteration = false;
  m_LoopActive = true;
}

void FrameLoopLayer::OnLoopRewind(FrameLoopMessage& message) {
  WaitForGpuIdle();
  if (m_FirstIteration) {
    m_FrameIdSpan = m_LastFrameId >= m_FirstFrameId ? m_LastFrameId - m_FirstFrameId + 1 : 0;
    m_FirstIteration = false;
  }
  m_FrameIdOffset += m_FrameIdSpan;
  m_LastIteration = m_Iterations && message.Iteration == m_Iterations;
  CloseCommandListsOpenedInRange();
  RestoreReferenceCounts();
  RestoreContents();
  RestoreResourceStates();
  RestoreFences();
  RewindSwapChains();
  RecordCommandListsAgain(message);
}

void FrameLoopLayer::OnLoopEnd() {
  if (!m_LoopActive) {
    return;
  }
  WaitForGpuIdle();
  m_Backups.clear();
  m_LoopActive = false;
  m_LastIteration = false;
  m_KeysCreatedInLoop.clear();
  ReleaseReplacedObjects();
}

void FrameLoopLayer::OnObjectCreated(ObjectKey key, IUnknown* object) {
  if (m_LoopActive) {
    m_KeysCreatedInLoop.insert(key);
  }
  if (!object) {
    return;
  }
  AddObject(key, object);
  if (m_LoopActive) {
    // An interface returned by the API holds a reference of its own.
    OnReferenced(m_ObjectIdentities.at(key), 1);
  }
}

void FrameLoopLayer::AddObject(ObjectKey key, IUnknown* object) {
  RemoveKey(key);
  IUnknown* identity = object;
  ComPtr<IUnknown> unknown;
  if (SUCCEEDED(object->QueryInterface(IID_PPV_ARGS(&unknown)))) {
    identity = unknown.Get();
  }
  m_ObjectIdentities[key] = identity;
  m_IdentityKeys[identity].insert(key);
  auto it = std::find(m_ReplacedIdentities.begin(), m_ReplacedIdentities.end(), identity);
  if (it != m_ReplacedIdentities.end()) {
    m_ReplacedIdentities.erase(it);
  }
}

void FrameLoopLayer::OnReferenced(IUnknown* identity, ULONG referencesAdded) {
  if (!m_LoopStartIdentities.count(identity)) {
    return;
  }
  m_ReferencedIdentities.insert(identity);
  if (!m_LoopStartReferenceCounts.count(identity)) {
    m_LoopStartReferenceCounts[identity] = GetReferenceCount(identity) - referencesAdded;
  }
}

void FrameLoopLayer::RemoveKey(ObjectKey key) {
  auto it = m_ObjectIdentities.find(key);
  if (it == m_ObjectIdentities.end()) {
    return;
  }
  IUnknown* identity = it->second;
  m_ObjectIdentities.erase(it);
  auto itKeys = m_IdentityKeys.find(identity);
  if (itKeys != m_IdentityKeys.end()) {
    itKeys->second.erase(key);
    if (itKeys->second.empty()) {
      m_IdentityKeys.erase(itKeys);
      m_ReferencedIdentities.erase(identity);
      // The range created the key again while its object was kept alive.
      if (m_LoopActive && !m_LoopStartIdentities.count(identity)) {
        m_ReplacedIdentities.push_back(identity);
      }
    }
  }
}

IUnknown* FrameLoopLayer::GetIdentity(ObjectKey key) {
  auto it = m_ObjectIdentities.find(key);
  return it == m_ObjectIdentities.end() ? nullptr : it->second;
}

IUnknown* FrameLoopLayer::GetIdentity(ObjectKey key, IUnknown* object) {
  if (IUnknown* identity = GetIdentity(key)) {
    return identity;
  }
  if (!object) {
    return nullptr;
  }
  AddObject(key, object);
  IUnknown* identity = m_ObjectIdentities.at(key);
  if (m_LoopActive && !m_KeysCreatedInLoop.count(key)) {
    m_LoopStartIdentities.insert(identity);
  }
  return identity;
}

void FrameLoopLayer::ForgetIdentity(IUnknown* identity) {
  auto it = m_IdentityKeys.find(identity);
  if (it == m_IdentityKeys.end()) {
    return;
  }
  for (ObjectKey key : it->second) {
    m_ObjectIdentities.erase(key);
  }
  m_IdentityKeys.erase(it);
  m_ReferencedIdentities.erase(identity);
}

ULONG FrameLoopLayer::GetReferenceCount(IUnknown* identity) {
  identity->AddRef();
  return identity->Release();
}

void FrameLoopLayer::SaveReferenceCounts() {
  m_LoopStartIdentities.clear();
  m_LoopStartReferenceCounts.clear();
  for (auto& [identity, keys] : m_IdentityKeys) {
    m_LoopStartIdentities.insert(identity);
  }
  m_ReferencedIdentities.clear();
}

void FrameLoopLayer::ReleaseReplacedObjects() {
  if (m_ReplacedIdentities.empty()) {
    return;
  }
  LOG_INFO << "Frame loop: releasing " << m_ReplacedIdentities.size()
           << " object(s) created in the loop range and replaced by later iterations";
  // Newest first, so that an object is released before the objects it references.
  for (auto it = m_ReplacedIdentities.rbegin(); it != m_ReplacedIdentities.rend(); ++it) {
    for (ULONG count = GetReferenceCount(*it); count > 0; --count) {
      (*it)->Release();
    }
  }
  m_ReplacedIdentities.clear();
}

void FrameLoopLayer::RestoreReferenceCounts() {
  for (auto& [identity, count] : m_LoopStartReferenceCounts) {
    if (!m_IdentityKeys.count(identity)) {
      Fail("an object that exists when the loop range starts was destroyed in it, so the range "
           "cannot start again with the same objects");
    }
  }
  for (IUnknown* identity : m_ReferencedIdentities) {
    auto it = m_LoopStartReferenceCounts.find(identity);
    if (it == m_LoopStartReferenceCounts.end()) {
      continue;
    }
    ULONG current = GetReferenceCount(identity);
    for (; current < it->second; ++current) {
      identity->AddRef();
    }
    for (; current > it->second; --current) {
      identity->Release();
    }
  }
  m_ReferencedIdentities.clear();
}

void FrameLoopLayer::SaveResourceStates() {
  m_LoopStartStates.clear();
  for (auto& [key, info] : m_Resources) {
    if (!info.TracksStates) {
      continue;
    }
    if (info.EnhancedState) {
      Fail(DescribeResource(key, info.Desc) +
           " was last transitioned with an enhanced barrier or created with a barrier layout. "
           "Restoring resource states set with enhanced barriers is not supported.");
    }
    m_LoopStartStates[key] = info.States;
  }
}

void FrameLoopLayer::BuildWriteSet() {
  std::set<ObjectKey> written;
  for (unsigned frame = m_Range.StartFrame; frame <= m_Range.EndFrame; ++frame) {
    const std::set<ObjectKey>& frameWritten = m_Analysis.Frames[frame - 1].Written;
    written.insert(frameWritten.begin(), frameWritten.end());
  }
  std::set<ObjectKey> writeSet;
  for (auto& [key, info] : m_Resources) {
    if (info.Kind == ResourceKind::BackBuffer || info.AccelerationStructure) {
      continue;
    }
    const bool shaderWritable = info.Desc.Flags & (D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS |
                                                   D3D12_RESOURCE_FLAG_ALLOW_RENDER_TARGET |
                                                   D3D12_RESOURCE_FLAG_ALLOW_DEPTH_STENCIL);
    // Resources written in the range but created in it are not restored.
    if (shaderWritable || written.count(key)) {
      writeSet.insert(key);
    }
  }

  // Restore in the order the resources were last used, so that of placed resources sharing
  // memory the one used last is written last. Resources never used go first.
  const std::vector<ObjectKey> used = m_ResourceUsage.GetOrderedResources();
  const std::set<ObjectKey> usedSet(used.begin(), used.end());
  std::vector<ObjectKey> ordered;
  for (ObjectKey key : writeSet) {
    if (!usedSet.count(key)) {
      ordered.push_back(key);
    }
  }
  for (ObjectKey key : used) {
    if (writeSet.count(key)) {
      ordered.push_back(key);
    }
  }

  ID3D12Device* device = GetDevice();
  m_Backups.clear();
  UINT64 gpuSize = 0;
  UINT64 cpuSize = 0;
  unsigned gpuCount = 0;
  unsigned cpuCount = 0;
  for (ObjectKey key : ordered) {
    ResourceInfo& info = m_Resources.at(key);
    // Tile mappings do not change in the range, so reserved resources are copied like the others.
    bool cpuVisible = false;
    if (info.Kind != ResourceKind::Reserved) {
      D3D12_HEAP_PROPERTIES heapProperties{};
      Check(info.Resource->GetHeapProperties(&heapProperties, nullptr),
            "GetHeapProperties for " + DescribeResource(key, info.Desc));
      cpuVisible = heapProperties.Type == D3D12_HEAP_TYPE_UPLOAD ||
                   heapProperties.Type == D3D12_HEAP_TYPE_READBACK ||
                   heapProperties.Type == D3D12_HEAP_TYPE_GPU_UPLOAD ||
                   (heapProperties.Type == D3D12_HEAP_TYPE_CUSTOM &&
                    heapProperties.CPUPageProperty != D3D12_CPU_PAGE_PROPERTY_NOT_AVAILABLE);
    }

    Backup backup{};
    backup.ResourceKey = key;
    backup.CpuVisible = cpuVisible;
    if (cpuVisible) {
      if (info.Desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER) {
        Fail(DescribeResource(key, info.Desc) +
             " is a texture on a CPU-visible heap that the loop range can write. Restoring "
             "such textures is not supported.");
      }
      backup.Data.resize(info.Desc.Width);
      cpuSize += info.Desc.Width;
      ++cpuCount;
    } else {
      D3D12_RESOURCE_DESC desc = info.Desc;
      desc.Alignment = 0;
      gpuSize += device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
      ++gpuCount;
    }
    if (info.TracksStates) {
      backup.States = m_LoopStartStates.at(key);
    }
    m_Backups.push_back(std::move(backup));
  }

  LOG_INFO << "Frame loop: restoring " << m_Backups.size() << " resources before every "
           << "iteration, " << gpuCount << " on GPU-only heaps (" << ToMegabytes(gpuSize)
           << ") and " << cpuCount << " CPU-visible (" << ToMegabytes(cpuSize) << ")";
  CheckVideoMemory(gpuSize);
}

void FrameLoopLayer::CheckVideoMemory(UINT64 required) {
  LUID luid = GetDevice()->GetAdapterLuid();
  ComPtr<IDXGIFactory4> factory;
  Check(CreateDXGIFactory1(IID_PPV_ARGS(&factory)), "CreateDXGIFactory1");
  ComPtr<IDXGIAdapter3> adapter;
  Check(factory->EnumAdapterByLuid(luid, IID_PPV_ARGS(&adapter)), "EnumAdapterByLuid");
  DXGI_QUERY_VIDEO_MEMORY_INFO memoryInfo{};
  Check(adapter->QueryVideoMemoryInfo(0, DXGI_MEMORY_SEGMENT_GROUP_LOCAL, &memoryInfo),
        "QueryVideoMemoryInfo");
  UINT64 available =
      memoryInfo.Budget > memoryInfo.CurrentUsage ? memoryInfo.Budget - memoryInfo.CurrentUsage : 0;
  if (required > available) {
    Fail("backing up the resources the loop range can write needs " + ToMegabytes(required) +
         " of video memory, but only " + ToMegabytes(available) +
         " is available. Loop the stream on a system with more video memory.");
  }
}

void FrameLoopLayer::CreateBackups() {
  ID3D12Device* device = GetDevice();
  D3D12_HEAP_PROPERTIES heapProperties{};
  heapProperties.Type = D3D12_HEAP_TYPE_DEFAULT;
  for (Backup& backup : m_Backups) {
    if (backup.CpuVisible) {
      continue;
    }
    const ResourceInfo& info = m_Resources.at(backup.ResourceKey);
    D3D12_RESOURCE_DESC desc = info.Desc;
    desc.Alignment = 0;
    const bool texture = desc.Dimension != D3D12_RESOURCE_DIMENSION_BUFFER;
    Check(device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &desc,
                                          texture ? D3D12_RESOURCE_STATE_COPY_DEST
                                                  : D3D12_RESOURCE_STATE_COMMON,
                                          nullptr, IID_PPV_ARGS(&backup.Resource)),
          "creating a backup of " + DescribeResource(backup.ResourceKey, info.Desc));
  }
}

void FrameLoopLayer::BackUpContents() {
  std::vector<D3D12_RESOURCE_BARRIER> before;
  std::vector<D3D12_RESOURCE_BARRIER> after;
  bool gpuCopies = false;
  for (Backup& backup : m_Backups) {
    if (backup.CpuVisible) {
      continue;
    }
    gpuCopies = true;
    ID3D12Resource* resource = m_Resources.at(backup.ResourceKey).Resource;
    // Buffers are in the common state and textures in it are promoted for the copy.
    for (UINT subresource = 0; subresource < backup.States.size(); ++subresource) {
      D3D12_RESOURCE_STATES state = backup.States[subresource];
      if (state != D3D12_RESOURCE_STATE_COMMON && !(state & D3D12_RESOURCE_STATE_COPY_SOURCE)) {
        before.push_back(
            MakeTransition(resource, subresource, state, D3D12_RESOURCE_STATE_COPY_SOURCE));
        after.push_back(
            MakeTransition(resource, subresource, D3D12_RESOURCE_STATE_COPY_SOURCE, state));
      }
    }
    if (!backup.States.empty()) {
      after.push_back(MakeTransition(backup.Resource.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                                     D3D12_RESOURCE_STATE_COPY_DEST,
                                     D3D12_RESOURCE_STATE_COPY_SOURCE));
    }
  }
  if (gpuCopies) {
    ID3D12GraphicsCommandList* commandList = BeginCommandList();
    if (!before.empty()) {
      commandList->ResourceBarrier(static_cast<UINT>(before.size()), before.data());
    }
    for (Backup& backup : m_Backups) {
      if (!backup.CpuVisible) {
        commandList->CopyResource(backup.Resource.Get(),
                                  m_Resources.at(backup.ResourceKey).Resource);
      }
    }
    if (!after.empty()) {
      commandList->ResourceBarrier(static_cast<UINT>(after.size()), after.data());
    }
    ExecuteAndWait(commandList);
  }

  for (Backup& backup : m_Backups) {
    if (!backup.CpuVisible) {
      continue;
    }
    const ResourceInfo& info = m_Resources.at(backup.ResourceKey);
    void* data{};
    D3D12_RANGE readRange{0, backup.Data.size()};
    Check(info.Resource->Map(0, &readRange, &data),
          "Map for " + DescribeResource(backup.ResourceKey, info.Desc));
    memcpy(backup.Data.data(), data, backup.Data.size());
    D3D12_RANGE writtenRange{0, 0};
    info.Resource->Unmap(0, &writtenRange);
  }
}

void FrameLoopLayer::RestoreContents() {
  const bool gpuCopies = std::any_of(m_Backups.begin(), m_Backups.end(),
                                     [](const Backup& backup) { return !backup.CpuVisible; });
  // A command list is begun only if it is executed, so that it is closed for the next reset.
  ID3D12GraphicsCommandList* commandList = gpuCopies ? BeginCommandList() : nullptr;
  std::vector<D3D12_RESOURCE_BARRIER> barriers;
  std::vector<D3D12_RESOURCE_BARRIER> after;
  for (Backup& backup : m_Backups) {
    if (backup.CpuVisible) {
      continue;
    }
    ResourceInfo& info = m_Resources.at(backup.ResourceKey);
    barriers.clear();
    if (info.Kind == ResourceKind::Placed || info.Kind == ResourceKind::Reserved) {
      // Makes this resource the active one of those sharing its memory, after the copies into
      // the resources restored before it.
      D3D12_RESOURCE_BARRIER barrier{};
      barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
      barrier.Aliasing.pResourceAfter = info.Resource;
      barriers.push_back(barrier);
    }
    // Textures in the common state are promoted for the copy and stay in the copy destination
    // state after it.
    for (UINT subresource = 0; subresource < backup.States.size(); ++subresource) {
      D3D12_RESOURCE_STATES current = info.States[subresource];
      if (current != D3D12_RESOURCE_STATE_COMMON && current != D3D12_RESOURCE_STATE_COPY_DEST) {
        barriers.push_back(
            MakeTransition(info.Resource, subresource, current, D3D12_RESOURCE_STATE_COPY_DEST));
      }
      D3D12_RESOURCE_STATES saved = backup.States[subresource];
      if (saved != D3D12_RESOURCE_STATE_COPY_DEST) {
        after.push_back(
            MakeTransition(info.Resource, subresource, D3D12_RESOURCE_STATE_COPY_DEST, saved));
      }
      info.States[subresource] = saved;
    }
    if (!barriers.empty()) {
      commandList->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
    }
    commandList->CopyResource(info.Resource, backup.Resource.Get());
  }
  if (gpuCopies) {
    if (!after.empty()) {
      commandList->ResourceBarrier(static_cast<UINT>(after.size()), after.data());
    }
    ExecuteAndWait(commandList);
  }

  for (Backup& backup : m_Backups) {
    if (!backup.CpuVisible) {
      continue;
    }
    const ResourceInfo& info = m_Resources.at(backup.ResourceKey);
    void* data{};
    D3D12_RANGE readRange{0, 0};
    Check(info.Resource->Map(0, &readRange, &data),
          "Map for " + DescribeResource(backup.ResourceKey, info.Desc));
    memcpy(data, backup.Data.data(), backup.Data.size());
    info.Resource->Unmap(0, nullptr);
  }
}

void FrameLoopLayer::RestoreResourceStates() {
  std::vector<D3D12_RESOURCE_BARRIER> barriers;
  for (auto& [key, saved] : m_LoopStartStates) {
    auto it = m_Resources.find(key);
    if (it == m_Resources.end()) {
      continue;
    }
    ResourceInfo& info = it->second;
    if (info.EnhancedState) {
      Fail(DescribeResource(key, info.Desc) +
           " was transitioned with an enhanced barrier in the loop range. Restoring resource "
           "states set with enhanced barriers is not supported.");
    }
    for (UINT subresource = 0; subresource < saved.size(); ++subresource) {
      if (info.States[subresource] != saved[subresource]) {
        barriers.push_back(MakeTransition(info.Resource, subresource, info.States[subresource],
                                          saved[subresource]));
        info.States[subresource] = saved[subresource];
      }
    }
  }
  if (barriers.empty()) {
    return;
  }
  ID3D12GraphicsCommandList* commandList = BeginCommandList();
  commandList->ResourceBarrier(static_cast<UINT>(barriers.size()), barriers.data());
  ExecuteAndWait(commandList);
}

void FrameLoopLayer::RestoreFences() {
  for (auto& [key, value] : m_LoopStartFenceValues) {
    auto it = m_Fences.find(key);
    if (it != m_Fences.end() && it->second->GetCompletedValue() != value) {
      Check(it->second->Signal(value), "setting fence O" + std::to_string(key) +
                                           " back to its value at the start of the loop range");
    }
  }
}

void FrameLoopLayer::RewindSwapChains() {
  for (ObjectKey key : m_PresentedSwapChains) {
    auto it = m_SwapChains.find(key);
    if (it == m_SwapChains.end()) {
      continue;
    }
    auto itStart = m_LoopStartBackBufferIndices.find(key);
    if (itStart == m_LoopStartBackBufferIndices.end()) {
      Fail("swap chain O" + std::to_string(key) +
           " presents for the first time in the loop range, so its back buffer index at the "
           "start of the range is unknown. Choose a range starting after its first present.");
    }
    ComPtr<IDXGISwapChain3> swapChain;
    Check(it->second->QueryInterface(IID_PPV_ARGS(&swapChain)),
          "IDXGISwapChain3 query for swap chain O" + std::to_string(key));
    DXGI_SWAP_CHAIN_DESC desc{};
    Check(swapChain->GetDesc(&desc), "IDXGISwapChain::GetDesc");
    for (UINT i = 0;
         i < desc.BufferCount && swapChain->GetCurrentBackBufferIndex() != itStart->second; ++i) {
      CopyPreviousBackBuffer(swapChain.Get());
      Check(swapChain->Present(0, 0), "presenting to rewind the swap chain back buffer index");
    }
    if (swapChain->GetCurrentBackBufferIndex() != itStart->second) {
      Fail("cannot rewind the back buffer index of swap chain O" + std::to_string(key));
    }
  }
  m_PresentedSwapChains.clear();
}

void FrameLoopLayer::CopyPreviousBackBuffer(IDXGISwapChain3* swapChain) {
  DXGI_SWAP_CHAIN_DESC desc{};
  Check(swapChain->GetDesc(&desc), "IDXGISwapChain::GetDesc");
  const UINT currentIndex = swapChain->GetCurrentBackBufferIndex();
  const UINT previousIndex = (currentIndex + desc.BufferCount - 1) % desc.BufferCount;
  ComPtr<ID3D12Resource> current;
  ComPtr<ID3D12Resource> previous;
  Check(swapChain->GetBuffer(currentIndex, IID_PPV_ARGS(&current)), "IDXGISwapChain::GetBuffer");
  Check(swapChain->GetBuffer(previousIndex, IID_PPV_ARGS(&previous)), "IDXGISwapChain::GetBuffer");

  D3D12_RESOURCE_BARRIER barriers[] = {
      MakeTransition(previous.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                     D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_SOURCE),
      MakeTransition(current.Get(), D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES,
                     D3D12_RESOURCE_STATE_PRESENT, D3D12_RESOURCE_STATE_COPY_DEST)};
  ID3D12GraphicsCommandList* commandList = BeginCommandList();
  commandList->ResourceBarrier(2, barriers);
  commandList->CopyResource(current.Get(), previous.Get());
  for (D3D12_RESOURCE_BARRIER& barrier : barriers) {
    std::swap(barrier.Transition.StateBefore, barrier.Transition.StateAfter);
  }
  commandList->ResourceBarrier(2, barriers);
  ExecuteAndWait(commandList);
}

ID3D12Device* FrameLoopLayer::GetDevice() {
  if (!m_Device) {
    Check(GetDirectQueue()->GetDevice(IID_PPV_ARGS(&m_Device)), "ID3D12CommandQueue::GetDevice");
  }
  return m_Device.Get();
}

ID3D12CommandQueue* FrameLoopLayer::GetDirectQueue() {
  for (auto& [key, queue] : m_Queues) {
    if (queue->GetDesc().Type == D3D12_COMMAND_LIST_TYPE_DIRECT) {
      return queue;
    }
  }
  Fail("no direct command queue executed work before the loop range");
}

ID3D12GraphicsCommandList* FrameLoopLayer::BeginCommandList() {
  if (!m_CommandList) {
    ID3D12Device* device = GetDevice();
    Check(device->CreateCommandAllocator(D3D12_COMMAND_LIST_TYPE_DIRECT,
                                         IID_PPV_ARGS(&m_CommandAllocator)),
          "CreateCommandAllocator");
    Check(device->CreateCommandList(0, D3D12_COMMAND_LIST_TYPE_DIRECT, m_CommandAllocator.Get(),
                                    nullptr, IID_PPV_ARGS(&m_CommandList)),
          "CreateCommandList");
    return m_CommandList.Get();
  }
  // The previous use was waited for.
  Check(m_CommandAllocator->Reset(), "ID3D12CommandAllocator::Reset");
  Check(m_CommandList->Reset(m_CommandAllocator.Get(), nullptr),
        "ID3D12GraphicsCommandList::Reset");
  return m_CommandList.Get();
}

void FrameLoopLayer::ExecuteAndWait(ID3D12GraphicsCommandList* commandList) {
  Check(commandList->Close(), "closing a command list");
  ID3D12CommandList* commandLists[] = {commandList};
  GetDirectQueue()->ExecuteCommandLists(1, commandLists);
  WaitForGpuIdle();
}

void FrameLoopLayer::WaitForGpuIdle() {
  if (m_Queues.empty()) {
    return;
  }
  // A fence per queue, so the signals of different queues cannot overwrite each other.
  ID3D12Device* device = GetDevice();
  std::vector<ComPtr<ID3D12Fence>> fences;
  for (auto& [key, queue] : m_Queues) {
    ComPtr<ID3D12Fence> fence;
    Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence");
    Check(queue->Signal(fence.Get(), 1), "ID3D12CommandQueue::Signal");
    fences.push_back(fence);
  }
  // DirectStorage queues write resources independently of the command queues. Submitting also
  // submits the requests the stream enqueued and has not submitted yet.
  for (auto& [key, queue] : m_DirectStorageQueues) {
    ComPtr<ID3D12Fence> fence;
    Check(device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(&fence)), "CreateFence");
    queue->EnqueueSignal(fence.Get(), 1);
    queue->Submit();
    fences.push_back(fence);
  }
  HANDLE event = CreateEvent(nullptr, FALSE, FALSE, nullptr);
  if (!event) {
    Fail("cannot create an event to wait for the GPU");
  }
  for (ComPtr<ID3D12Fence>& fence : fences) {
    if (fence->GetCompletedValue() < 1) {
      HRESULT hr = fence->SetEventOnCompletion(1, event);
      if (FAILED(hr)) {
        CloseHandle(event);
        Check(hr, "ID3D12Fence::SetEventOnCompletion");
      }
      WaitForSingleObject(event, INFINITE);
    }
    if (fence->GetCompletedValue() == UINT64_MAX) {
      CloseHandle(event);
      Fail("the device was removed (" +
           std::to_string(static_cast<unsigned>(device->GetDeviceRemovedReason())) + ")");
    }
  }
  CloseHandle(event);
}

} // namespace DirectX
} // namespace gits
