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
#include "resourceDump.h"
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
  CapturePlayerGpuAddressService* GpuAddressService{};
};

void DumpExecuteIndirect(std::ofstream& stream, const ExecuteIndirectState& state);

class PipelineStateExecuteIndirectDump : public ResourceDump {
public:
  ~PipelineStateExecuteIndirectDump();
  // Returns empty pointer if the buffers can't be read back.
  std::shared_ptr<ExecuteIndirectArguments> StageArguments(ID3D12GraphicsCommandList* commandList,
                                                           unsigned byteStride,
                                                           unsigned maxCommandCount,
                                                           ID3D12Resource* argumentBuffer,
                                                           UINT64 argumentBufferOffset,
                                                           BarrierState argumentBufferState,
                                                           ID3D12Resource* countBuffer,
                                                           UINT64 countBufferOffset,
                                                           BarrierState countBufferState);

private:
  struct ArgumentsDumpInfo : public DumpInfo {
    unsigned ByteStride{};
    unsigned MaxCommandCount{};
    DumpInfo CountDumpInfo;
    std::shared_ptr<ExecuteIndirectArguments> Arguments;
  };

  void DumpStagedResource(DumpInfo& dumpInfo) override;
};

} // namespace DirectX
} // namespace gits
