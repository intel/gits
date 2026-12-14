// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "command.h"
#include "capturePlayerGpuAddressService.h"

#include <atomic>
#include <fstream>
#include <memory>
#include <optional>
#include <vector>

namespace gits {
namespace DirectX {

struct ExecuteIndirectCommandSignature {
  ObjectKey Key{};
  ObjectKey RootSignatureKey{};
  std::unique_ptr<PointerArgument<D3D12_COMMAND_SIGNATURE_DESC>> Desc;
};

// Content of the argument and count buffers read back from the GPU. Filled by the dumping thread,
// the other fields are valid only when Ready is set.
struct ExecuteIndirectArguments {
  std::atomic<bool> Ready{};
  std::optional<unsigned> CountBufferValue;
  unsigned CommandCount{};
  std::vector<uint8_t> Data;
};

struct ExecuteIndirectState {
  CommandKey Key{};
  const ExecuteIndirectCommandSignature* CommandSignature{};
  unsigned MaxCommandCount{};
  ObjectKey ArgumentBufferKey{};
  UINT64 ArgumentBufferOffset{};
  ObjectKey CountBufferKey{};
  UINT64 CountBufferOffset{};
  // Empty if the buffers could not be read back.
  std::shared_ptr<ExecuteIndirectArguments> Arguments;
  // DispatchRays arguments the stream holds for the command, whose shader tables are dumped.
  // Empty if the command does not dispatch rays or the stream does not hold them.
  std::optional<D3D12_DISPATCH_RAYS_DESC> DispatchRays;
  CapturePlayerGpuAddressService* GpuAddressService{};
};

void DumpExecuteIndirect(std::ofstream& stream, const ExecuteIndirectState& state);

// Dumps the resource and the offset a GPU address from the stream points to
void DumpCaptureGpuAddress(std::ofstream& stream,
                           CapturePlayerGpuAddressService* gpuAddressService,
                           D3D12_GPU_VIRTUAL_ADDRESS address);

} // namespace DirectX
} // namespace gits
