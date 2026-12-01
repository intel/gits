// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandListWritesLayer.h"

namespace gits {
namespace DirectX {

namespace {

ObjectKey GetCopyTilesDestination(ObjectKey tiledResourceKey,
                                  ObjectKey bufferKey,
                                  D3D12_TILE_COPY_FLAGS flags) {
  return flags & D3D12_TILE_COPY_FLAG_SWIZZLED_TILED_RESOURCE_TO_LINEAR_BUFFER ? bufferKey
                                                                               : tiledResourceKey;
}

} // namespace

void CommandListWritesLayer::OnCommandListWrites(ObjectKey commandListKey,
                                                 const std::vector<ObjectKey>& resourceKeys) {
  for (ObjectKey resourceKey : resourceKeys) {
    OnCommandListWrite(commandListKey, resourceKey);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandListCopyResourceCommand& c) {
  if (!c.Skip) {
    OnCommandListWrite(c.m_Object.Key, c.m_pDstResource.Key);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandListCopyBufferRegionCommand& c) {
  if (!c.Skip) {
    OnCommandListWrite(c.m_Object.Key, c.m_pDstBuffer.Key);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandListCopyTextureRegionCommand& c) {
  if (!c.Skip) {
    OnCommandListWrite(c.m_Object.Key, c.m_pDst.ResourceKey);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandListCopyTilesCommand& c) {
  if (!c.Skip) {
    OnCommandListWrite(c.m_Object.Key, GetCopyTilesDestination(c.m_pTiledResource.Key,
                                                               c.m_pBuffer.Key, c.m_Flags.Value));
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandListResolveSubresourceCommand& c) {
  if (!c.Skip) {
    OnCommandListWrite(c.m_Object.Key, c.m_pDstResource.Key);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandListResolveQueryDataCommand& c) {
  if (!c.Skip) {
    OnCommandListWrite(c.m_Object.Key, c.m_pDestinationBuffer.Key);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandList1ResolveSubresourceRegionCommand& c) {
  if (!c.Skip) {
    OnCommandListWrite(c.m_Object.Key, c.m_pDstResource.Key);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandList1AtomicCopyBufferUINTCommand& c) {
  if (!c.Skip) {
    OnCommandListWrite(c.m_Object.Key, c.m_pDstBuffer.Key);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandList1AtomicCopyBufferUINT64Command& c) {
  if (!c.Skip) {
    OnCommandListWrite(c.m_Object.Key, c.m_pDstBuffer.Key);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandList12CopyBufferRegionsCommand& c) {
  if (!c.Skip) {
    OnCommandListWrites(c.m_Object.Key, c.m_ppDestBuffers.Keys);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandList12CopyTextureRegionsCommand& c) {
  if (c.Skip) {
    return;
  }
  for (unsigned i = 0; i < c.m_NumCopyDescs.Value; ++i) {
    const bool bufferToTexture =
        c.m_pCopyDescs.Value[i].Type == D3D12_TEXTURE_COPY_DESC_TYPE_BUFFER_TO_TEXTURE;
    OnCommandListWrite(c.m_Object.Key, bufferToTexture ? c.m_pCopyDescs.SourceOrTextureKeys[i]
                                                       : c.m_pCopyDescs.DestOrBufferKeys[i]);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandList12CopyResourcesCommand& c) {
  if (!c.Skip) {
    OnCommandListWrites(c.m_Object.Key, c.m_ppDestResources.Keys);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandList12CopyTilesAsyncCommand& c) {
  if (!c.Skip) {
    OnCommandListWrite(c.m_Object.Key, GetCopyTilesDestination(c.m_pTiledResource.Key,
                                                               c.m_pBuffer.Key, c.m_Flags.Value));
  }
}

void CommandListWritesLayer::Post(
    ID3D12GraphicsCommandList12ResolveSubresourceRegionAsyncCommand& c) {
  if (!c.Skip) {
    OnCommandListWrite(c.m_Object.Key, c.m_pDestResource.Key);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandList12ResolveQueryDataAsyncCommand& c) {
  if (!c.Skip) {
    OnCommandListWrite(c.m_Object.Key, c.m_pDestBuffer.Key);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandList12ClearTextureSubresourcesCommand& c) {
  if (!c.Skip) {
    OnCommandListWrites(c.m_Object.Key, c.m_pClearDescs.ResourceKeys);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandList12FillBuffersCommand& c) {
  if (!c.Skip) {
    OnCommandListWrites(c.m_Object.Key, c.m_pFillDescs.ResourceKeys);
  }
}

void CommandListWritesLayer::Post(ID3D12GraphicsCommandListSOSetTargetsCommand& c) {
  if (!c.Skip) {
    OnCommandListWrites(c.m_Object.Key, c.m_pViews.BufferLocationKeys);
    OnCommandListWrites(c.m_Object.Key, c.m_pViews.BufferFilledSizeLocationKeys);
  }
}

} // namespace DirectX
} // namespace gits
