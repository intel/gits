// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once
#include "arguments.h"

#include "commandsAuto.h"
#include "resourceStateTracker.h"
#include "resourceDump.h"
#include "keyUtils.h"
#include "directx.h"

#include <unordered_set>
#include <map>

namespace gits {
namespace DirectX {

class ResourceDumpService {
public:
  ResourceDumpService();
  void CreateResource(ObjectKey resourceKey,
                      ID3D12Resource* resource,
                      D3D12_RESOURCE_STATES initialState);
  void CreateResource(ObjectKey resourceKey,
                      ID3D12Resource* resource,
                      D3D12_BARRIER_LAYOUT initialLayout);
  void DestroyResource(ObjectKey resourceKey);
  void CommandListCall(CommandKey callKey, ID3D12GraphicsCommandList* commandList);
  void ResourceBarrier(ID3D12GraphicsCommandListResourceBarrierCommand& c);
  void ResourceBarrier(ID3D12GraphicsCommandList7BarrierCommand& c);
  void ResourceBarrier(ID3D12GraphicsCommandList11WaitBarrierCommand& c);
  void ResourceBarrier(ID3D12GraphicsCommandList11SignalBarrierCommand& c);
  void ExecuteCommandLists(CommandKey key,
                           ObjectKey commandQueueKey,
                           ID3D12CommandQueue* commandQueue,
                           ID3D12CommandList** commandLists,
                           unsigned commandListNum);
  void CommandQueueWait(CommandKey key,
                        ObjectKey commandQueueKey,
                        ObjectKey fenceKey,
                        UINT64 fenceValue);
  void CommandQueueSignal(CommandKey key,
                          ObjectKey commandQueueKey,
                          ObjectKey fenceKey,
                          UINT64 fenceValue);
  void FenceSignal(CommandKey key, ObjectKey fenceKey, UINT64 fenceValue);
  void DirectStorageQueueWait(CommandKey key,
                              ObjectKey queueKey,
                              ObjectKey fenceKey,
                              UINT64 fenceValue);
  void DirectStorageQueueSignal(CommandKey key,
                                ObjectKey queueKey,
                                ObjectKey fenceKey,
                                UINT64 fenceValue);
  void DirectStorageQueueSubmit(ObjectKey queueKey);

private:
  ConfigKeySet m_ResourceKeys;
  ConfigKeySet m_CallKeys;
  std::wstring m_DumpPath;
  std::map<ObjectKey, ID3D12Resource*> m_Resources;
  ResourceStateTracker m_ResourceStateTracker;
  ResourceDump m_ResourceDump;
};

} // namespace DirectX
} // namespace gits
