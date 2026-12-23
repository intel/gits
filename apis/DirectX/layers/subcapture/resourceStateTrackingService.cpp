// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "resourceStateTrackingService.h"
#include "arguments.h"
#include "stateTrackingService.h"
#include "subcaptureRecorder.h"
#include "commandsAuto.h"
#include "commandSerializersAuto.h"
#include "commandsCustom.h"
#include "commandSerializersCustom.h"
#include "resourceSizeUtils.h"
#include "resourceResidencyService.h"
#include "log.h"

namespace gits {
namespace DirectX {

void ResourceStateTrackingService::ResourceBarrier(ObjectKey commandListKey,
                                                   D3D12_RESOURCE_BARRIER* barriers,
                                                   std::vector<ObjectKey>& resourceKeys,
                                                   std::vector<ObjectKey>& resourceAfterKeys) {
  ResourceBarriers resourceBarriers;
  resourceBarriers.Barriers.resize(resourceKeys.size());
  for (unsigned i = 0; i < resourceKeys.size(); ++i) {
    resourceBarriers.Barriers[i] = barriers[i];
  }
  resourceBarriers.ResourceKeys = resourceKeys;
  resourceBarriers.ResourceAfterKeys = resourceAfterKeys;
  m_BarriersByCommandList[commandListKey].push_back(std::move(resourceBarriers));
}

void ResourceStateTrackingService::ResourceBarrier(ObjectKey commandListKey,
                                                   D3D12_BARRIER_GROUP* barriers,
                                                   unsigned barriersNum,
                                                   std::vector<ObjectKey>& objectKeys) {
  ResourceBarriers resourceBarriers;
  unsigned objectKeyIndex = 0;
  for (unsigned i = 0; i < barriersNum; ++i) {
    D3D12_BARRIER_GROUP& barrierGroup = barriers[i];
    if (barrierGroup.Type == D3D12_BARRIER_TYPE_TEXTURE) {
      for (unsigned j = 0; j < barrierGroup.NumBarriers; ++j) {
        resourceBarriers.Layouts.push_back(barrierGroup.pTextureBarriers[j]);
        resourceBarriers.ResourceKeys.push_back(objectKeys[objectKeyIndex]);
        ++objectKeyIndex;
      }
    } else if (barrierGroup.Type == D3D12_BARRIER_TYPE_BUFFER ||
               barrierGroup.Type == D3D12_BARRIER_TYPE_DESCRIPTOR_HEAP) {
      objectKeyIndex += barrierGroup.NumBarriers;
    }
  }
  m_BarriersByCommandList[commandListKey].push_back(std::move(resourceBarriers));
}

void ResourceStateTrackingService::ExecuteCommandLists(std::vector<ObjectKey>& commandListKeys) {
  for (ObjectKey key : commandListKeys) {
    auto it = m_BarriersByCommandList.find(key);
    if (it != m_BarriersByCommandList.end()) {
      for (ResourceBarriers& barriers : it->second) {
        if (!barriers.Barriers.empty()) {
          ResourceBarrier(barriers.Barriers, barriers.ResourceKeys, barriers.ResourceAfterKeys);
        } else {
          ResourceBarrier(barriers.Layouts, barriers.ResourceKeys);
        }
      }
      m_BarriersByCommandList.erase(it);
    }
  }
}

void ResourceStateTrackingService::CommandListReset(ObjectKey commandListKey) {
  m_BarriersByCommandList.erase(commandListKey);
}

void ResourceStateTrackingService::ResourceBarrier(std::vector<D3D12_RESOURCE_BARRIER>& barriers,
                                                   std::vector<ObjectKey>& resourceKeys,
                                                   std::vector<ObjectKey>& resourceAfterKeys) {
  for (unsigned i = 0; i < barriers.size(); ++i) {
    if (barriers[i].Type == D3D12_RESOURCE_BARRIER_TYPE_TRANSITION) {
      D3D12_RESOURCE_STATES stateAfter = barriers[i].Transition.StateAfter;
      ResourceStates& states = GetResourceStates(resourceKeys[i]);
      unsigned subresource = barriers[i].Transition.Subresource;
      if (subresource == D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES) {
        states.AllEqual = true;
        for (unsigned j = 0; j < states.SubresourceStates.size(); ++j) {
          states.SubresourceStates[j].State = stateAfter;
          states.SubresourceStates[j].Enhanced = false;
        }
      } else {
        states.AllEqual = false;
        states.SubresourceStates[subresource].State = stateAfter;
        states.SubresourceStates[subresource].Enhanced = false;
      }
    } else if (barriers[i].Type == D3D12_RESOURCE_BARRIER_TYPE_ALIASING) {
      auto keys = std::make_pair(resourceKeys[i], resourceAfterKeys[i]);
      unsigned& count = m_AliasingBarriersCounted[keys];
      ++count;
      m_AliasingBarriersOrdered.push_back(std::make_pair(keys, count));
    }
  }
}

void ResourceStateTrackingService::ResourceBarrier(std::vector<D3D12_TEXTURE_BARRIER>& barriers,
                                                   std::vector<ObjectKey>& resourceKeys) {
  for (unsigned i = 0; i < barriers.size(); ++i) {
    ResourceStates& states = GetResourceStates(resourceKeys[i]);
    D3D12_BARRIER_SUBRESOURCE_RANGE& range = barriers[i].Subresources;
    if (range.NumMipLevels == 0) {
      if (range.IndexOrFirstMipLevel == 0XFFFFFFFF) {
        states.AllEqual = true;
        for (unsigned j = 0; j < states.SubresourceStates.size(); ++j) {
          states.SubresourceStates[j].Layout = barriers[i].LayoutAfter;
          states.SubresourceStates[j].Enhanced = true;
        }
      } else {
        states.AllEqual = false;
        states.SubresourceStates[range.IndexOrFirstMipLevel].Layout = barriers[i].LayoutAfter;
        states.SubresourceStates[range.IndexOrFirstMipLevel].Enhanced = true;
      }
    } else {
      D3D12_RESOURCE_DESC desc = barriers[i].pResource->GetDesc();
      unsigned arraySize =
          desc.Dimension == D3D12_RESOURCE_DIMENSION_TEXTURE3D ? 1 : desc.DepthOrArraySize;
      const size_t rangeSize =
          static_cast<size_t>(range.NumPlanes) * range.NumArraySlices * range.NumMipLevels;
      states.AllEqual = rangeSize == states.SubresourceStates.size();
      for (unsigned planeSlice = range.FirstPlane; planeSlice < range.FirstPlane + range.NumPlanes;
           ++planeSlice) {
        for (unsigned arraySlice = range.FirstArraySlice;
             arraySlice < range.FirstArraySlice + range.NumArraySlices; ++arraySlice) {
          for (unsigned mipLevel = range.IndexOrFirstMipLevel;
               mipLevel < range.IndexOrFirstMipLevel + range.NumMipLevels; ++mipLevel) {
            unsigned subresourceIndex = mipLevel + (arraySlice * desc.MipLevels) +
                                        (planeSlice * desc.MipLevels * arraySize);
            states.SubresourceStates[subresourceIndex].Layout = barriers[i].LayoutAfter;
            states.SubresourceStates[subresourceIndex].Enhanced = true;
          }
        }
      }
    }
  }
}

void ResourceStateTrackingService::AddResource(ObjectKey deviceKey,
                                               ID3D12Resource* resource,
                                               ObjectKey resourceKey,
                                               D3D12_RESOURCE_STATES initialState,
                                               bool recreateState) {
  if (deviceKey) {
    m_DeviceKey = deviceKey;
  }
  ResourceStates& states = m_ResourceStates[resourceKey];
  states.SubresourceStates.resize(GetSubresourcesCount(resource));
  D3D12_RESOURCE_DESC desc = resource->GetDesc();
  states.IsBuffer = desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
  states.Flags = desc.Flags;
  for (unsigned i = 0; i < states.SubresourceStates.size(); ++i) {
    states.SubresourceStates[i].State = initialState;
    states.SubresourceStates[i].Enhanced = false;
  }
  if (recreateState) {
    m_RecreateStateResources.insert(resourceKey);
  }
}

void ResourceStateTrackingService::AddResource(ObjectKey deviceKey,
                                               ID3D12Resource* resource,
                                               ObjectKey resourceKey,
                                               D3D12_BARRIER_LAYOUT initialState,
                                               bool recreateState) {
  if (deviceKey) {
    m_DeviceKey = deviceKey;
  }
  ResourceStates& states = m_ResourceStates[resourceKey];
  states.SubresourceStates.resize(GetSubresourcesCount(resource));
  D3D12_RESOURCE_DESC desc = resource->GetDesc();
  states.IsBuffer = desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER;
  states.Flags = desc.Flags;
  for (unsigned i = 0; i < states.SubresourceStates.size(); ++i) {
    states.SubresourceStates[i].Layout = initialState;
    states.SubresourceStates[i].Enhanced = true;
  }
  if (recreateState) {
    m_RecreateStateResources.insert(resourceKey);
  }
}

D3D12_RESOURCE_STATES ResourceStateTrackingService::GetResourceState(D3D12_BARRIER_LAYOUT layout) {
  D3D12_RESOURCE_STATES state{};
  switch (layout) {
  case D3D12_BARRIER_LAYOUT_COMMON:
    break;
  case D3D12_BARRIER_LAYOUT_GENERIC_READ:
    state = D3D12_RESOURCE_STATE_GENERIC_READ;
    break;
  case D3D12_BARRIER_LAYOUT_RENDER_TARGET:
    state = D3D12_RESOURCE_STATE_RENDER_TARGET;
    break;
  case D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS:
    state = D3D12_RESOURCE_STATE_UNORDERED_ACCESS;
    break;
  case D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE:
    state = D3D12_RESOURCE_STATE_DEPTH_WRITE;
    break;
  case D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ:
    state = D3D12_RESOURCE_STATE_DEPTH_READ;
    break;
  case D3D12_BARRIER_LAYOUT_SHADER_RESOURCE:
    state =
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    break;
  case D3D12_BARRIER_LAYOUT_COPY_SOURCE:
    state = D3D12_RESOURCE_STATE_COPY_SOURCE;
    break;
  case D3D12_BARRIER_LAYOUT_COPY_DEST:
    state = D3D12_RESOURCE_STATE_COPY_DEST;
    break;
  case D3D12_BARRIER_LAYOUT_RESOLVE_SOURCE:
    state = D3D12_RESOURCE_STATE_RESOLVE_SOURCE;
    break;
  case D3D12_BARRIER_LAYOUT_RESOLVE_DEST:
    state = D3D12_RESOURCE_STATE_RESOLVE_DEST;
    break;
  case D3D12_BARRIER_LAYOUT_SHADING_RATE_SOURCE:
    state = D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
    break;
  default:
    static bool logged = false;
    if (!logged) {
      LOG_ERROR << "Barrier layout not handled " << layout << "!";
      logged = true;
    }
  }
  return state;
}

D3D12_BARRIER_LAYOUT ResourceStateTrackingService::GetResourceLayout(D3D12_RESOURCE_STATES state) {
  D3D12_BARRIER_LAYOUT layout = D3D12_BARRIER_LAYOUT_UNDEFINED;
  switch (state) {
  case D3D12_RESOURCE_STATE_COMMON:
    layout = D3D12_BARRIER_LAYOUT_COMMON;
    break;
  case D3D12_RESOURCE_STATE_RENDER_TARGET:
    layout = D3D12_BARRIER_LAYOUT_RENDER_TARGET;
    break;
  case D3D12_RESOURCE_STATE_UNORDERED_ACCESS:
    layout = D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS;
    break;
  case D3D12_RESOURCE_STATE_DEPTH_WRITE:
    layout = D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_WRITE;
    break;
  case D3D12_RESOURCE_STATE_DEPTH_READ:
    layout = D3D12_BARRIER_LAYOUT_DEPTH_STENCIL_READ;
    break;
  case D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE:
    layout = D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
    break;
  case D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE:
    layout = D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
    break;
  case D3D12_RESOURCE_STATE_COPY_DEST:
    layout = D3D12_BARRIER_LAYOUT_COPY_DEST;
    break;
  case D3D12_RESOURCE_STATE_COPY_SOURCE:
    layout = D3D12_BARRIER_LAYOUT_COPY_SOURCE;
    break;
  case D3D12_RESOURCE_STATE_RESOLVE_DEST:
    layout = D3D12_BARRIER_LAYOUT_RESOLVE_DEST;
    break;
  case D3D12_RESOURCE_STATE_RESOLVE_SOURCE:
    layout = D3D12_BARRIER_LAYOUT_RESOLVE_SOURCE;
    break;
  case D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE:
    layout = D3D12_BARRIER_LAYOUT_SHADING_RATE_SOURCE;
    break;
  default: {
    // Read states can be combined. The buffer-only bits, which are part of
    // D3D12_RESOURCE_STATE_GENERIC_READ, have no layout.
    constexpr D3D12_RESOURCE_STATES bufferStates = D3D12_RESOURCE_STATE_VERTEX_AND_CONSTANT_BUFFER |
                                                   D3D12_RESOURCE_STATE_INDEX_BUFFER |
                                                   D3D12_RESOURCE_STATE_INDIRECT_ARGUMENT;
    constexpr D3D12_RESOURCE_STATES shaderResource =
        D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE | D3D12_RESOURCE_STATE_PIXEL_SHADER_RESOURCE;
    constexpr D3D12_RESOURCE_STATES genericRead = shaderResource | D3D12_RESOURCE_STATE_COPY_SOURCE;
    constexpr D3D12_RESOURCE_STATES directQueueGenericRead =
        genericRead | D3D12_RESOURCE_STATE_DEPTH_READ | D3D12_RESOURCE_STATE_RESOLVE_SOURCE |
        D3D12_RESOURCE_STATE_SHADING_RATE_SOURCE;
    const D3D12_RESOURCE_STATES readState = state & ~bufferStates;
    const auto isSubsetOf = [readState](D3D12_RESOURCE_STATES states) {
      return readState && !(readState & ~states);
    };
    if (isSubsetOf(shaderResource)) {
      layout = D3D12_BARRIER_LAYOUT_SHADER_RESOURCE;
    } else if (isSubsetOf(genericRead)) {
      layout = D3D12_BARRIER_LAYOUT_GENERIC_READ;
    } else if (isSubsetOf(directQueueGenericRead)) {
      layout = readState & D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE
                   ? D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ_COMPUTE_QUEUE_ACCESSIBLE
                   : D3D12_BARRIER_LAYOUT_DIRECT_QUEUE_GENERIC_READ;
    } else {
      static bool logged = false;
      if (!logged) {
        LOG_ERROR << "Resource state not handled " << state << "!";
        logged = true;
      }
    }
  }
  }
  return layout;
}

D3D12_BARRIER_LAYOUT ResourceStateTrackingService::GetCopySourceLayout(D3D12_RESOURCE_FLAGS flags) {
  if (flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) {
    return D3D12_BARRIER_LAYOUT_COMMON;
  }
  return D3D12_BARRIER_LAYOUT_COPY_SOURCE;
}

D3D12_BARRIER_LAYOUT ResourceStateTrackingService::GetCopyDestLayout(D3D12_RESOURCE_FLAGS flags) {
  if (flags & D3D12_RESOURCE_FLAG_ALLOW_SIMULTANEOUS_ACCESS) {
    return D3D12_BARRIER_LAYOUT_COMMON;
  }
  return D3D12_BARRIER_LAYOUT_COPY_DEST;
}

void ResourceStateTrackingService::DestroyResource(ObjectKey resourceKey) {
  m_RecreateStateResources.erase(resourceKey);
}

ObjectKey ResourceStateTrackingService::GetDeviceKeyForRestore() const {
  if (m_DeviceKey != ObjectKey{}) {
    return m_DeviceKey;
  }
  return m_StateService.GetDeviceKey();
}

ResourceStateTrackingService::ResourceStates& ResourceStateTrackingService::GetResourceStates(
    ObjectKey resourceKey) {
  auto it = m_ResourceStates.find(resourceKey);
  GITS_ASSERT(it != m_ResourceStates.end());
  return it->second;
}

D3D12_RESOURCE_STATES ResourceStateTrackingService::GetResourceState(ObjectKey resourceKey) {
  ResourceStates& states = GetResourceStates(resourceKey);
  if (states.SubresourceStates[0].Enhanced) {
    static bool logged = false;
    if (!logged) {
      LOG_WARNING << "ResourceStateTrackingService - converting enhanced barrier layout to legacy "
                     "barrier state.";
      logged = true;
    }
    return GetResourceState(states.SubresourceStates[0].Layout);
  }
  return states.SubresourceStates[0].State;
}

D3D12_BARRIER_LAYOUT ResourceStateTrackingService::GetResourceLayout(ObjectKey resourceKey) {
  ResourceStates& states = GetResourceStates(resourceKey);
  if (!states.SubresourceStates[0].Enhanced) {
    static bool logged = false;
    if (!logged) {
      LOG_WARNING << "ResourceStateTrackingService - converting legacy barrier state to enhanced "
                     "barrier layout.";
      logged = true;
    }
    return GetResourceLayout(states.SubresourceStates[0].State);
  }
  return states.SubresourceStates[0].Layout;
}

void ResourceStateTrackingService::RestoreResourceStates(
    const std::vector<ObjectKey>& orderedResources) {
  if (orderedResources.empty() && m_AliasingBarriersOrdered.empty()) {
    return;
  }

  const ObjectKey deviceKey = GetDeviceKeyForRestore();
  GITS_ASSERT(deviceKey != ObjectKey{}, "Device key must be available for resource state restore");

  ObjectKey commandQueueKey = m_StateService.GetUniqueObjectKey();
  D3D12_COMMAND_QUEUE_DESC commandQueueDesc{};
  commandQueueDesc.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
  ID3D12DeviceCreateCommandQueueCommand createCommandQueue;
  createCommandQueue.Key = m_StateService.GetUniqueCommandKey();
  createCommandQueue.m_Object.Key = deviceKey;
  createCommandQueue.m_pDesc.Value = &commandQueueDesc;
  createCommandQueue.m_riid.Value = IID_ID3D12CommandQueue;
  createCommandQueue.m_ppCommandQueue.Key = commandQueueKey;
  m_StateService.GetRecorder().Record(ID3D12DeviceCreateCommandQueueSerializer(createCommandQueue));

  ObjectKey commandAllocatorKey = m_StateService.GetUniqueObjectKey();
  ID3D12DeviceCreateCommandAllocatorCommand createCommandAllocator;
  createCommandAllocator.Key = m_StateService.GetUniqueCommandKey();
  createCommandAllocator.m_Object.Key = deviceKey;
  createCommandAllocator.m_type.Value = D3D12_COMMAND_LIST_TYPE_DIRECT;
  createCommandAllocator.m_riid.Value = IID_ID3D12CommandAllocator;
  createCommandAllocator.m_ppCommandAllocator.Key = commandAllocatorKey;
  m_StateService.GetRecorder().Record(
      ID3D12DeviceCreateCommandAllocatorSerializer(createCommandAllocator));

  ObjectKey commandListKey = m_StateService.GetUniqueObjectKey();
  ID3D12DeviceCreateCommandListCommand createCommandList;
  createCommandList.Key = m_StateService.GetUniqueCommandKey();
  createCommandList.m_Object.Key = deviceKey;
  createCommandList.m_nodeMask.Value = 0;
  createCommandList.m_pCommandAllocator.Key = createCommandAllocator.m_ppCommandAllocator.Key;
  createCommandList.m_type.Value = D3D12_COMMAND_LIST_TYPE_DIRECT;
  createCommandList.m_pInitialState.Value = nullptr;
  createCommandList.m_riid.Value = IID_ID3D12CommandList;
  createCommandList.m_ppCommandList.Key = commandListKey;
  m_StateService.GetRecorder().Record(ID3D12DeviceCreateCommandListSerializer(createCommandList));

  ObjectKey fenceKey = m_StateService.GetUniqueObjectKey();
  ID3D12DeviceCreateFenceCommand createFence;
  createFence.Key = m_StateService.GetUniqueCommandKey();
  createFence.m_Object.Key = deviceKey;
  createFence.m_InitialValue.Value = 0;
  createFence.m_Flags.Value = D3D12_FENCE_FLAG_NONE;
  createFence.m_riid.Value = IID_ID3D12Fence;
  createFence.m_ppFence.Key = fenceKey;
  m_StateService.GetRecorder().Record(ID3D12DeviceCreateFenceSerializer(createFence));

  ResourceResidencyService residencyService(m_StateService, deviceKey);

  for (ObjectKey resourceKey : orderedResources) {
    if (m_RecreateStateResources.find(resourceKey) == m_RecreateStateResources.end()) {
      continue;
    }
    if (!m_StateService.StateRestored(resourceKey)) {
      continue;
    }

    auto writeResourceBarrier = [&](unsigned subresource, D3D12_RESOURCE_STATES beforeState,
                                    D3D12_RESOURCE_STATES afterState) {
      residencyService.AddResource(resourceKey);

      ID3D12GraphicsCommandListResourceBarrierCommand barrierCommand;
      barrierCommand.Key = m_StateService.GetUniqueCommandKey();
      barrierCommand.m_Object.Key = commandListKey;
      barrierCommand.m_NumBarriers.Value = 1;
      D3D12_RESOURCE_BARRIER barrier{};
      barrierCommand.m_pBarriers.Value = &barrier;
      barrierCommand.m_pBarriers.Size = 1;
      barrierCommand.m_pBarriers.ResourceKeys.resize(1);
      barrierCommand.m_pBarriers.ResourceAfterKeys.resize(1);
      barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
      barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
      barrier.Transition.Subresource = subresource;
      barrier.Transition.StateBefore = beforeState;
      barrier.Transition.StateAfter = afterState;
      barrierCommand.m_pBarriers.ResourceKeys[0] = resourceKey;
      m_StateService.GetRecorder().Record(
          ID3D12GraphicsCommandListResourceBarrierSerializer(barrierCommand));
    };

    auto writeResourceEnhancedBarrier = [&](unsigned subresource, D3D12_BARRIER_LAYOUT beforeLayout,
                                            D3D12_BARRIER_LAYOUT afterLayout) {
      residencyService.AddResource(resourceKey);

      ID3D12GraphicsCommandList7BarrierCommand barrierCommand;
      barrierCommand.Key = m_StateService.GetUniqueCommandKey();
      barrierCommand.m_Object.Key = commandListKey;
      barrierCommand.m_NumBarrierGroups.Value = 1;

      D3D12_TEXTURE_BARRIER barrier{};
      barrier.SyncBefore = D3D12_BARRIER_SYNC_NONE;
      barrier.SyncAfter = D3D12_BARRIER_SYNC_NONE;
      barrier.AccessBefore = D3D12_BARRIER_ACCESS_NO_ACCESS;
      barrier.AccessAfter = D3D12_BARRIER_ACCESS_NO_ACCESS;
      barrier.LayoutBefore = beforeLayout;
      barrier.LayoutAfter = afterLayout;
      barrier.Subresources.IndexOrFirstMipLevel = subresource;

      D3D12_BARRIER_GROUP barrierGroup{};
      barrierCommand.m_pBarrierGroups.Value = &barrierGroup;
      barrierCommand.m_pBarrierGroups.Size = 1;
      barrierCommand.m_pBarrierGroups.ObjectKeys.resize(1);
      barrierGroup.Type = D3D12_BARRIER_TYPE_TEXTURE;
      barrierGroup.NumBarriers = 1;
      barrierGroup.pTextureBarriers = &barrier;

      barrierCommand.m_pBarrierGroups.ObjectKeys[0] = resourceKey;
      m_StateService.GetRecorder().Record(
          ID3D12GraphicsCommandList7BarrierSerializer(barrierCommand));
    };

    ResourceStates& resourceStates = GetResourceStates(resourceKey);
    const D3D12_BARRIER_LAYOUT copyDestLayout = GetCopyDestLayout(resourceStates.Flags);
    // Buffers are created in the common state and decay back to it after the content copy.
    const D3D12_RESOURCE_STATES copyDestState =
        resourceStates.IsBuffer ? D3D12_RESOURCE_STATE_COMMON : D3D12_RESOURCE_STATE_COPY_DEST;

    if (resourceStates.AllEqual) {
      if (!resourceStates.SubresourceStates[0].Enhanced) {
        if (resourceStates.SubresourceStates[0].State != copyDestState) {
          writeResourceBarrier(D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, copyDestState,
                               resourceStates.SubresourceStates[0].State);
        }
      } else {
        if (!resourceStates.IsBuffer &&
            resourceStates.SubresourceStates[0].Layout != copyDestLayout &&
            resourceStates.SubresourceStates[0].Layout != D3D12_BARRIER_LAYOUT_UNDEFINED) {
          writeResourceEnhancedBarrier(D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, copyDestLayout,
                                       resourceStates.SubresourceStates[0].Layout);
        }
      }
    } else {
      for (unsigned i = 0; i < resourceStates.SubresourceStates.size(); ++i) {
        if (!resourceStates.SubresourceStates[i].Enhanced) {
          if (resourceStates.SubresourceStates[i].State != copyDestState) {
            writeResourceBarrier(i, copyDestState, resourceStates.SubresourceStates[i].State);
          }
        } else {
          if (!resourceStates.IsBuffer &&
              resourceStates.SubresourceStates[i].Layout != copyDestLayout &&
              resourceStates.SubresourceStates[i].Layout != D3D12_BARRIER_LAYOUT_UNDEFINED) {
            writeResourceEnhancedBarrier(i, copyDestLayout,
                                         resourceStates.SubresourceStates[i].Layout);
          }
        }
      }
    }
  }

  for (auto& it : m_AliasingBarriersOrdered) {
    AliasingBarrierKeys& keys = it.first;
    if (keys.first && !m_StateService.StateRestored(keys.first) ||
        keys.second && !m_StateService.StateRestored(keys.second)) {
      continue;
    }

    unsigned count = m_AliasingBarriersCounted[keys];
    if (it.second != count) {
      continue;
    }
    if (keys.first && m_ResourceStates.find(keys.first) == m_ResourceStates.end() ||
        keys.second && m_ResourceStates.find(keys.second) == m_ResourceStates.end()) {
      continue;
    }

    residencyService.AddResource(keys.first);
    residencyService.AddResource(keys.second);

    ID3D12GraphicsCommandListResourceBarrierCommand barrierCommand;
    barrierCommand.Key = m_StateService.GetUniqueCommandKey();
    barrierCommand.m_Object.Key = commandListKey;
    barrierCommand.m_NumBarriers.Value = 1;
    D3D12_RESOURCE_BARRIER barrier{};
    barrierCommand.m_pBarriers.Value = &barrier;
    barrierCommand.m_pBarriers.Size = 1;
    barrierCommand.m_pBarriers.ResourceKeys.resize(1);
    barrierCommand.m_pBarriers.ResourceAfterKeys.resize(1);
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_ALIASING;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrierCommand.m_pBarriers.ResourceKeys[0] = keys.first;
    barrierCommand.m_pBarriers.ResourceAfterKeys[0] = keys.second;
    m_StateService.GetRecorder().Record(
        ID3D12GraphicsCommandListResourceBarrierSerializer(barrierCommand));
  }

  ID3D12GraphicsCommandListCloseCommand commandListClose;
  commandListClose.Key = m_StateService.GetUniqueCommandKey();
  commandListClose.m_Object.Key = commandListKey;
  m_StateService.GetRecorder().Record(ID3D12GraphicsCommandListCloseSerializer(commandListClose));

  residencyService.RecordMakeResident();

  ID3D12CommandQueueExecuteCommandListsCommand executeCommandLists;
  executeCommandLists.Key = m_StateService.GetUniqueCommandKey();
  executeCommandLists.m_Object.Key = commandQueueKey;
  executeCommandLists.m_NumCommandLists.Value = 1;
  executeCommandLists.m_ppCommandLists.Value = reinterpret_cast<ID3D12CommandList**>(1);
  executeCommandLists.m_ppCommandLists.Size = 1;
  executeCommandLists.m_ppCommandLists.Keys.resize(1);
  executeCommandLists.m_ppCommandLists.Keys[0] = commandListKey;
  m_StateService.GetRecorder().Record(
      ID3D12CommandQueueExecuteCommandListsSerializer(executeCommandLists));

  ID3D12CommandQueueSignalCommand commandQueueSignal;
  commandQueueSignal.Key = m_StateService.GetUniqueCommandKey();
  commandQueueSignal.m_Object.Key = commandQueueKey;
  commandQueueSignal.m_pFence.Key = fenceKey;
  commandQueueSignal.m_Value.Value = 1;
  m_StateService.GetRecorder().Record(ID3D12CommandQueueSignalSerializer(commandQueueSignal));

  ID3D12FenceGetCompletedValueCommand GetCompletedValue;
  GetCompletedValue.Key = m_StateService.GetUniqueCommandKey();
  GetCompletedValue.m_Object.Key = fenceKey;
  GetCompletedValue.m_Result.Value = 1;
  m_StateService.GetRecorder().Record(ID3D12FenceGetCompletedValueSerializer(GetCompletedValue));

  IUnknownReleaseCommand releaseFence;
  releaseFence.Key = m_StateService.GetUniqueCommandKey();
  releaseFence.m_Object.Key = fenceKey;
  m_StateService.GetRecorder().Record(IUnknownReleaseSerializer(releaseFence));

  IUnknownReleaseCommand releaseCommandList;
  releaseCommandList.Key = m_StateService.GetUniqueCommandKey();
  releaseCommandList.m_Object.Key = commandListKey;
  m_StateService.GetRecorder().Record(IUnknownReleaseSerializer(releaseCommandList));

  IUnknownReleaseCommand releaseCommandAllocator;
  releaseCommandAllocator.Key = m_StateService.GetUniqueCommandKey();
  releaseCommandAllocator.m_Object.Key = commandAllocatorKey;
  m_StateService.GetRecorder().Record(IUnknownReleaseSerializer(releaseCommandAllocator));

  IUnknownReleaseCommand releaseCommandQueue;
  releaseCommandQueue.Key = m_StateService.GetUniqueCommandKey();
  releaseCommandQueue.m_Object.Key = commandQueueKey;
  m_StateService.GetRecorder().Record(IUnknownReleaseSerializer(releaseCommandQueue));

  residencyService.RecordEvict();
}

void ResourceStateTrackingService::RestoreBackBufferState(ObjectKey commandQueueKey,
                                                          ObjectKey resourceKey,
                                                          D3D12_RESOURCE_STATES beforeState) {
  const ObjectKey deviceKey = GetDeviceKeyForRestore();
  GITS_ASSERT(deviceKey != ObjectKey{},
              "Device key must be available for back buffer state restore");

  ResourceStates& resourceStates = GetResourceStates(resourceKey);
  std::vector<D3D12_RESOURCE_BARRIER> barriers;
  auto addBarrier = [&](unsigned subresource, const SubresourceState& subresourceState) {
    const D3D12_RESOURCE_STATES afterState = subresourceState.Enhanced
                                                 ? GetResourceState(subresourceState.Layout)
                                                 : subresourceState.State;
    if (afterState == beforeState) {
      return;
    }
    D3D12_RESOURCE_BARRIER barrier{};
    barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    barrier.Flags = D3D12_RESOURCE_BARRIER_FLAG_NONE;
    barrier.Transition.Subresource = subresource;
    barrier.Transition.StateBefore = beforeState;
    barrier.Transition.StateAfter = afterState;
    barriers.push_back(barrier);
  };
  if (resourceStates.AllEqual) {
    addBarrier(D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES, resourceStates.SubresourceStates[0]);
  } else {
    for (unsigned i = 0; i < resourceStates.SubresourceStates.size(); ++i) {
      addBarrier(i, resourceStates.SubresourceStates[i]);
    }
  }
  if (barriers.empty()) {
    return;
  }

  ObjectKey commandAllocatorKey = m_StateService.GetUniqueObjectKey();
  ID3D12DeviceCreateCommandAllocatorCommand createCommandAllocator;
  createCommandAllocator.Key = m_StateService.GetUniqueCommandKey();
  createCommandAllocator.m_Object.Key = deviceKey;
  createCommandAllocator.m_type.Value = D3D12_COMMAND_LIST_TYPE_DIRECT;
  createCommandAllocator.m_riid.Value = IID_ID3D12CommandAllocator;
  createCommandAllocator.m_ppCommandAllocator.Key = commandAllocatorKey;
  m_StateService.GetRecorder().Record(
      ID3D12DeviceCreateCommandAllocatorSerializer(createCommandAllocator));

  ObjectKey commandListKey = m_StateService.GetUniqueObjectKey();
  ID3D12DeviceCreateCommandListCommand createCommandList;
  createCommandList.Key = m_StateService.GetUniqueCommandKey();
  createCommandList.m_Object.Key = deviceKey;
  createCommandList.m_nodeMask.Value = 0;
  createCommandList.m_pCommandAllocator.Key = createCommandAllocator.m_ppCommandAllocator.Key;
  createCommandList.m_type.Value = D3D12_COMMAND_LIST_TYPE_DIRECT;
  createCommandList.m_pInitialState.Value = nullptr;
  createCommandList.m_riid.Value = IID_ID3D12CommandList;
  createCommandList.m_ppCommandList.Key = commandListKey;
  m_StateService.GetRecorder().Record(ID3D12DeviceCreateCommandListSerializer(createCommandList));

  ObjectKey fenceKey = m_StateService.GetUniqueObjectKey();
  ID3D12DeviceCreateFenceCommand createFence;
  createFence.Key = m_StateService.GetUniqueCommandKey();
  createFence.m_Object.Key = deviceKey;
  createFence.m_InitialValue.Value = 0;
  createFence.m_Flags.Value = D3D12_FENCE_FLAG_NONE;
  createFence.m_riid.Value = IID_ID3D12Fence;
  createFence.m_ppFence.Key = fenceKey;
  m_StateService.GetRecorder().Record(ID3D12DeviceCreateFenceSerializer(createFence));

  ID3D12GraphicsCommandListResourceBarrierCommand barrierCommand;
  barrierCommand.Key = m_StateService.GetUniqueCommandKey();
  barrierCommand.m_Object.Key = commandListKey;
  barrierCommand.m_NumBarriers.Value = static_cast<UINT>(barriers.size());
  barrierCommand.m_pBarriers.Value = barriers.data();
  barrierCommand.m_pBarriers.Size = barriers.size();
  barrierCommand.m_pBarriers.ResourceKeys.assign(barriers.size(), resourceKey);
  barrierCommand.m_pBarriers.ResourceAfterKeys.resize(barriers.size());
  m_StateService.GetRecorder().Record(
      ID3D12GraphicsCommandListResourceBarrierSerializer(barrierCommand));

  ID3D12GraphicsCommandListCloseCommand commandListClose;
  commandListClose.Key = m_StateService.GetUniqueCommandKey();
  commandListClose.m_Object.Key = commandListKey;
  m_StateService.GetRecorder().Record(ID3D12GraphicsCommandListCloseSerializer(commandListClose));

  ID3D12CommandQueueExecuteCommandListsCommand executeCommandLists;
  executeCommandLists.Key = m_StateService.GetUniqueCommandKey();
  executeCommandLists.m_Object.Key = commandQueueKey;
  executeCommandLists.m_NumCommandLists.Value = 1;
  executeCommandLists.m_ppCommandLists.Value = reinterpret_cast<ID3D12CommandList**>(1);
  executeCommandLists.m_ppCommandLists.Size = 1;
  executeCommandLists.m_ppCommandLists.Keys.resize(1);
  executeCommandLists.m_ppCommandLists.Keys[0] = commandListKey;
  m_StateService.GetRecorder().Record(
      ID3D12CommandQueueExecuteCommandListsSerializer(executeCommandLists));

  ID3D12CommandQueueSignalCommand commandQueueSignal;
  commandQueueSignal.Key = m_StateService.GetUniqueCommandKey();
  commandQueueSignal.m_Object.Key = commandQueueKey;
  commandQueueSignal.m_pFence.Key = fenceKey;
  commandQueueSignal.m_Value.Value = 1;
  m_StateService.GetRecorder().Record(ID3D12CommandQueueSignalSerializer(commandQueueSignal));

  ID3D12FenceGetCompletedValueCommand GetCompletedValue;
  GetCompletedValue.Key = m_StateService.GetUniqueCommandKey();
  GetCompletedValue.m_Object.Key = fenceKey;
  GetCompletedValue.m_Result.Value = 1;
  m_StateService.GetRecorder().Record(ID3D12FenceGetCompletedValueSerializer(GetCompletedValue));

  IUnknownReleaseCommand releaseFence;
  releaseFence.Key = m_StateService.GetUniqueCommandKey();
  releaseFence.m_Object.Key = fenceKey;
  m_StateService.GetRecorder().Record(IUnknownReleaseSerializer(releaseFence));

  IUnknownReleaseCommand releaseCommandList;
  releaseCommandList.Key = m_StateService.GetUniqueCommandKey();
  releaseCommandList.m_Object.Key = commandListKey;
  m_StateService.GetRecorder().Record(IUnknownReleaseSerializer(releaseCommandList));

  IUnknownReleaseCommand releaseCommandAllocator;
  releaseCommandAllocator.Key = m_StateService.GetUniqueCommandKey();
  releaseCommandAllocator.m_Object.Key = commandAllocatorKey;
  m_StateService.GetRecorder().Record(IUnknownReleaseSerializer(releaseCommandAllocator));
}

} // namespace DirectX
} // namespace gits
