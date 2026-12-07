// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandListWritesLayer.h"
#include "commandListRecordingService.h"
#include "frameLoopAnalysisFile.h"
#include "frameLoop.h"
#include "resourceUsageTrackingService.h"
#include "messageBus.h"

#include <d3d12.h>
#include <dxgi1_4.h>
#include <wrl/client.h>

#include <map>
#include <set>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gits {
namespace DirectX {

// Puts the GPU state a looped frame range changes back to what it was when the range first
// started, before every repeated iteration of the range.
//
// The stream reader announces the iterations with TOPIC_FRAME_LOOP_BEGIN, TOPIC_FRAME_LOOP_REWIND
// and TOPIC_FRAME_LOOP_END. At BEGIN the layer waits for the GPU to be idle, saves fence values,
// swap chain back buffer indices and resource states, and backs up the contents of the resources
// the range can write (the write set). At REWIND it waits for the GPU to be idle and restores all
// of them.
//
// The write set holds every resource that shaders, render targets or depth targets can write, and
// every resource the analysis recorded as written by copies, resolves or CPU writes in the range.
// Swap chain back buffers and acceleration structures are excluded. Contents of resources on
// GPU-only heaps are copied to and from committed backups, contents of CPU-visible buffers to and
// from CPU memory. Placed resources can alias, so they are restored in the order they were last
// used, so that the one used last is written last.
//
// There is no API to move a swap chain back buffer index backwards. At REWIND, every swap chain
// that presented in the range presents again until its back buffer index is the one it had at
// BEGIN. Before each of those presents the buffer presented last is copied into the current back
// buffer, so the window keeps showing the last frame.
//
// Waiting for the GPU to be idle includes the DirectStorage queues the stream submitted requests to.
//
// Buffers and textures with simultaneous access decay to the common state when the GPU is idle, so
// only the states of the other textures are tracked and restored.
//
// Command lists executed in the range belong to it, whenever they were recorded. The commands
// recorded into command lists from the earliest frame the range executes a recording of are kept
// (see CommandListRecordingService). At REWIND, the recordings started before BEGIN that the range
// executes, or that were open at BEGIN and that the range closes, are recorded again from the kept
// commands, and so are the bundles recorded before BEGIN that the range executes and then records
// again: they are added to the REWIND message, and the player runs them through all the layers as
// if they were read from the stream.
//
// Objects are tracked by identity (their IUnknown), since the player can hold several keys for the
// same object. Objects are not destroyed while the range repeats: a release that would destroy one
// is skipped in every iteration but the last, which releases them as the stream does. The
// reference counts of the objects that exist at BEGIN are put back at REWIND. An object created
// in the range is replaced when the next iteration creates its key again; the replaced objects
// are released when the loop ends.
class FrameLoopLayer : public CommandListWritesLayer {
public:
  FrameLoopLayer();
  ~FrameLoopLayer() override;
  FrameLoopLayer(const FrameLoopLayer&) = delete;
  FrameLoopLayer& operator=(const FrameLoopLayer&) = delete;

  // Fed by CommandListRecordingLayer, which must be the first pre layer.
  CommandListRecordingService& GetCommandListRecordings() {
    return m_CommandListRecordings;
  }

  void Post(ID3D12DeviceCreateCommittedResourceCommand& c) override;
  void Post(ID3D12Device4CreateCommittedResource1Command& c) override;
  void Post(ID3D12Device8CreateCommittedResource2Command& c) override;
  void Post(ID3D12Device10CreateCommittedResource3Command& c) override;
  void Post(ID3D12Device16CreateCommittedResource4Command& c) override;
  void Post(ID3D12DeviceCreatePlacedResourceCommand& c) override;
  void Post(ID3D12Device8CreatePlacedResource1Command& c) override;
  void Post(ID3D12Device10CreatePlacedResource2Command& c) override;
  void Post(ID3D12Device16CreatePlacedResource3Command& c) override;
  void Post(ID3D12DeviceCreateReservedResourceCommand& c) override;
  void Post(ID3D12Device4CreateReservedResource1Command& c) override;
  void Post(ID3D12Device10CreateReservedResource2Command& c) override;
  void Post(INTC_D3D12_CreateCommittedResourceCommand& c) override;
  void Post(INTC_D3D12_CreatePlacedResourceCommand& c) override;
  void Post(INTC_D3D12_CreateReservedResourceCommand& c) override;
  void Post(IDXGISwapChainGetBufferCommand& c) override;
  void Pre(IUnknownAddRefCommand& c) override;
  void Pre(IUnknownReleaseCommand& c) override;
  void Post(IUnknownReleaseCommand& c) override;

  void Post(ID3D12DeviceCreateCommandListCommand& c) override;
  void Post(ID3D12Device4CreateCommandList1Command& c) override;
  void Post(ID3D12GraphicsCommandListResetCommand& c) override;
  void Post(ID3D12GraphicsCommandListCloseCommand& c) override;
  void Post(ID3D12GraphicsCommandListResourceBarrierCommand& c) override;
  void Post(ID3D12GraphicsCommandList7BarrierCommand& c) override;
  void Post(ID3D12GraphicsCommandList11WaitBarrierCommand& c) override;
  void Post(ID3D12GraphicsCommandList11SignalBarrierCommand& c) override;
  void Post(ID3D12GraphicsCommandListExecuteBundleCommand& c) override;

  void Post(ID3D12CommandQueueExecuteCommandListsCommand& c) override;
  void Post(ID3D12CommandQueueSignalCommand& c) override;
  void Post(ID3D12CommandQueueWaitCommand& c) override;
  void Post(ID3D12DeviceCreateFenceCommand& c) override;
  void Post(ID3D12FenceSignalCommand& c) override;
  void Post(ID3D12Device3EnqueueMakeResidentCommand& c) override;
  void Post(IDStorageQueueEnqueueRequestCommand& c) override;
  void Post(IDStorageQueue3EnqueueRequestsCommand& c) override;
  void Post(IDStorageQueueEnqueueSignalCommand& c) override;
  void Post(IDStorageQueueSubmitCommand& c) override;

  void Post(IDXGISwapChainPresentCommand& c) override;
  void Post(IDXGISwapChain1Present1Command& c) override;

  void Pre(xellSleepCommand& c) override;
  void Pre(xellAddMarkerDataCommand& c) override;
  void Pre(xefgSwapChainSetPresentIdCommand& c) override;
  void Pre(xefgSwapChainTagFrameConstantsCommand& c) override;
  void Pre(xefgSwapChainD3D12TagFrameResourceCommand& c) override;

  // Called by ObjectCreationLayer for every object a command creates, with a null object if it
  // was not created or completes later.
  void OnObjectCreated(ObjectKey key, IUnknown* object);

protected:
  void OnCommandListWrite(ObjectKey commandListKey, ObjectKey resourceKey) override;

private:
  enum class ResourceKind {
    Committed,
    Placed,
    Reserved,
    BackBuffer,
  };
  struct ResourceInfo {
    ID3D12Resource* Resource{};
    D3D12_RESOURCE_DESC Desc{};
    ResourceKind Kind{};
    bool AccelerationStructure{};
    // Only textures without simultaneous access keep their state when the GPU is idle.
    bool TracksStates{};
    std::vector<D3D12_RESOURCE_STATES> States;
    // The state was last set with a barrier layout, which cannot be restored.
    bool EnhancedState{};
  };
  struct Transition {
    ObjectKey ResourceKey{};
    UINT Subresource{};
    D3D12_RESOURCE_STATES After{};
  };
  // State changes recorded into a command list since its last reset, applied when it executes.
  struct CommandListInfo {
    std::vector<Transition> Transitions;
    std::set<ObjectKey> EnhancedBarrierResources;
    std::set<ObjectKey> Bundles;
  };
  struct Backup {
    ObjectKey ResourceKey{};
    // GPU-only resources are copied into a committed resource, CPU-visible buffers into memory.
    bool CpuVisible{};
    Microsoft::WRL::ComPtr<ID3D12Resource> Resource;
    std::vector<char> Data;
    // Subresource states at BEGIN.
    std::vector<D3D12_RESOURCE_STATES> States;
  };

  void ValidateRange();
  template <typename Command>
  void AddResource(Command& c,
                   ResourceKind kind,
                   D3D12_RESOURCE_STATES initialState,
                   bool initialLayout = false);
  void AddQueue(ObjectKey key, ID3D12CommandQueue* queue);
  void OnEnhancedBarriers(ObjectKey commandListKey, const D3D12_BARRIER_GROUPs_Argument& groups);
  void OnPresent(ObjectKey swapChainKey, IDXGISwapChain* swapChain, UINT flags);
  void StartCommandList(ObjectKey key);
  void OnCommandListOpened(ObjectKey key, void* commandList);
  void CloseCommandListsOpenedInRange();
  void RecordCommandListsAgain(FrameLoopMessage& message);
  void OnRecordingBeforeRange(ObjectKey commandListKey);
  void ShiftFrameId(uint32_t& frameId);

  void OnLoopBegin();
  void OnLoopRewind(FrameLoopMessage& message);
  void OnLoopEnd();

  void AddObject(ObjectKey key, IUnknown* object);
  void RemoveKey(ObjectKey key);
  IUnknown* GetIdentity(ObjectKey key);
  // The identity of the object, added if the player resolved it without a creation seen by the
  // layer (shaders compiled in background threads).
  IUnknown* GetIdentity(ObjectKey key, IUnknown* object);
  void ForgetIdentity(IUnknown* identity);
  static ULONG GetReferenceCount(IUnknown* identity);
  void SaveReferenceCounts();
  void OnReferenced(IUnknown* identity, ULONG referencesAdded);
  void RestoreReferenceCounts();
  void ReleaseReplacedObjects();

  void SaveResourceStates();
  void BuildWriteSet();
  void CheckVideoMemory(UINT64 required);
  void CreateBackups();
  void BackUpContents();
  void RestoreContents();
  void RestoreResourceStates();
  void RestoreFences();
  void RewindSwapChains();
  void CopyPreviousBackBuffer(IDXGISwapChain3* swapChain);

  ID3D12Device* GetDevice();
  ID3D12CommandQueue* GetDirectQueue();
  ID3D12GraphicsCommandList* BeginCommandList();
  void ExecuteAndWait(ID3D12GraphicsCommandList* commandList);
  void WaitForGpuIdle();

private:
  stream::FrameLoopRange m_Range;
  unsigned m_Iterations{};
  FrameLoopAnalysis m_Analysis;
  std::vector<unsigned> m_Subscriptions;
  bool m_LoopActive{};
  // The last iteration releases the objects as the stream does.
  bool m_LastIteration{};

  std::unordered_map<ObjectKey, ResourceInfo> m_Resources;
  std::unordered_map<ObjectKey, CommandListInfo> m_CommandLists;
  ResourceUsageTrackingService m_ResourceUsage;

  // Not owned.
  std::map<ObjectKey, ID3D12CommandQueue*> m_Queues;
  std::map<ObjectKey, ID3D12Fence*> m_Fences;
  std::map<ObjectKey, IDXGISwapChain*> m_SwapChains;
  std::map<ObjectKey, IDStorageQueue*> m_DirectStorageQueues;

  // Saved at BEGIN.
  std::map<ObjectKey, UINT64> m_LoopStartFenceValues;
  std::map<ObjectKey, UINT> m_LoopStartBackBufferIndices;
  std::unordered_map<ObjectKey, std::vector<D3D12_RESOURCE_STATES>> m_LoopStartStates;
  std::vector<Backup> m_Backups;

  // Objects created by the stream: identity by key, keys by identity. Not owned.
  std::unordered_map<ObjectKey, IUnknown*> m_ObjectIdentities;
  std::unordered_map<IUnknown*, std::unordered_set<ObjectKey>> m_IdentityKeys;
  // Objects alive at BEGIN. Some of them may have been destroyed without the player noticing
  // (for example by a pending release applied when a background compilation completes), so they
  // are only accessed once the stream uses them in the range.
  std::unordered_set<IUnknown*> m_LoopStartIdentities;
  // Keys created since BEGIN.
  std::unordered_set<ObjectKey> m_KeysCreatedInLoop;
  // Objects created in the range whose keys a later iteration created again, in the order they
  // were replaced. They are released when the loop ends.
  std::vector<IUnknown*> m_ReplacedIdentities;
  // Reference counts at BEGIN of the objects alive then that the range references, read when the
  // range first references them.
  std::unordered_map<IUnknown*, ULONG> m_LoopStartReferenceCounts;
  // Objects alive at BEGIN that the range referenced since BEGIN or the last REWIND.
  std::unordered_set<IUnknown*> m_ReferencedIdentities;
  ULONG m_StreamReleaseResult{};

  // Command lists open for recording, and the ones open at BEGIN. Not owned.
  std::map<ObjectKey, ID3D12GraphicsCommandList*> m_OpenCommandLists;
  std::set<ObjectKey> m_LoopStartOpenCommandLists;

  // Recordings started before BEGIN that the range needs, recorded again at REWIND.
  CommandListRecordingService m_CommandListRecordings;
  // Command lists the first iteration reset or created.
  std::set<ObjectKey> m_CommandListsResetInRange;
  // Bundles recorded before BEGIN that the first iteration executed.
  std::set<ObjectKey> m_BundlesExecutedFromBeforeRange;
  std::set<ObjectKey> m_CommandListsRecordedAgain;
  bool m_ReportedCommandListsRecordedAgain{};

  // XeLL frame ids and XeFG present ids must keep increasing, so the ids of every repeated
  // iteration are shifted by the span of ids of the first one.
  uint32_t m_FrameIdOffset{};
  uint32_t m_FrameIdSpan{};
  std::set<uint32_t> m_XellFramesInRange;
  std::set<uint32_t> m_XellFramesStartedInRange;
  uint32_t m_FirstFrameId{UINT32_MAX};
  uint32_t m_LastFrameId{};
  bool m_FirstIteration{};

  // Swap chains presented since BEGIN or the last REWIND.
  std::set<ObjectKey> m_PresentedSwapChains;

  Microsoft::WRL::ComPtr<ID3D12Device> m_Device;
  Microsoft::WRL::ComPtr<ID3D12CommandAllocator> m_CommandAllocator;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList> m_CommandList;
};

} // namespace DirectX
} // namespace gits
