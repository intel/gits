// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"

namespace gits {
namespace DirectX {

// Reports the destination of every copy, resolve, clear and fill recorded into a command list, and
// the stream output targets and their filled size buffers. Writes by shaders, render targets and
// depth targets are not reported.
class CommandListWritesLayer : public Layer {
public:
  explicit CommandListWritesLayer(const std::string& name) : Layer(name) {}

  void Post(ID3D12GraphicsCommandListCopyResourceCommand& c) override;
  void Post(ID3D12GraphicsCommandListCopyBufferRegionCommand& c) override;
  void Post(ID3D12GraphicsCommandListCopyTextureRegionCommand& c) override;
  void Post(ID3D12GraphicsCommandListCopyTilesCommand& c) override;
  void Post(ID3D12GraphicsCommandListResolveSubresourceCommand& c) override;
  void Post(ID3D12GraphicsCommandListResolveQueryDataCommand& c) override;
  void Post(ID3D12GraphicsCommandList1ResolveSubresourceRegionCommand& c) override;
  void Post(ID3D12GraphicsCommandList1AtomicCopyBufferUINTCommand& c) override;
  void Post(ID3D12GraphicsCommandList1AtomicCopyBufferUINT64Command& c) override;
  void Post(ID3D12GraphicsCommandList12CopyBufferRegionsCommand& c) override;
  void Post(ID3D12GraphicsCommandList12CopyTextureRegionsCommand& c) override;
  void Post(ID3D12GraphicsCommandList12CopyResourcesCommand& c) override;
  void Post(ID3D12GraphicsCommandList12CopyTilesAsyncCommand& c) override;
  void Post(ID3D12GraphicsCommandList12ResolveSubresourceRegionAsyncCommand& c) override;
  void Post(ID3D12GraphicsCommandList12ResolveQueryDataAsyncCommand& c) override;
  void Post(ID3D12GraphicsCommandList12ClearTextureSubresourcesCommand& c) override;
  void Post(ID3D12GraphicsCommandList12FillBuffersCommand& c) override;
  void Post(ID3D12GraphicsCommandListSOSetTargetsCommand& c) override;

protected:
  virtual void OnCommandListWrite(ObjectKey commandListKey, ObjectKey resourceKey) = 0;

private:
  void OnCommandListWrites(ObjectKey commandListKey, const std::vector<ObjectKey>& resourceKeys);
};

} // namespace DirectX
} // namespace gits
