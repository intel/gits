// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "resourceDump.h"
#include "pipelineStateExecuteIndirectDump.h"
#include "pipelineStateDispatchRaysDump.h"
#include "shaderAccessInstrumentation.h"
#include "shaderAccessesReadback.h"

#include <memory>
#include <vector>
#include <wrl/client.h>

namespace gits {
namespace DirectX {

// Reads back the buffers whose content is a part of the dumped pipeline state.
class PipelineStateBufferReadback : public ResourceDump, public ShaderAccessesReadback {
public:
  ~PipelineStateBufferReadback();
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
  // Returns empty pointer if the buffer can't be read back.
  std::shared_ptr<ShaderTableContent> StageShaderTable(ID3D12GraphicsCommandList* commandList,
                                                       ID3D12Resource* buffer,
                                                       UINT64 offset,
                                                       UINT64 size,
                                                       BarrierState bufferState);
  // Reads back the packed accesses instrumented shaders recorded, which are at the start of the
  // buffer. The buffer and the objects the instrumented command uses are kept alive until it is
  // read back.
  void StageShaderAccesses(ID3D12GraphicsCommandList* commandList,
                           ID3D12Resource* buffer,
                           BarrierState bufferState,
                           std::shared_ptr<ShaderAccesses> accesses,
                           std::vector<Microsoft::WRL::ComPtr<IUnknown>> keepAlive) override;

private:
  struct ArgumentsDumpInfo : public DumpInfo {
    unsigned ByteStride{};
    unsigned MaxCommandCount{};
    DumpInfo CountDumpInfo;
    std::shared_ptr<ExecuteIndirectArguments> Arguments;
  };
  struct ShaderTableDumpInfo : public DumpInfo {
    std::shared_ptr<ShaderTableContent> Content;
  };
  struct ShaderAccessesDumpInfo : public DumpInfo {
    Microsoft::WRL::ComPtr<ID3D12Resource> Buffer;
    std::vector<Microsoft::WRL::ComPtr<IUnknown>> KeepAlive;
    std::shared_ptr<ShaderAccesses> Accesses;
  };

  void DumpStagedResource(DumpInfo& dumpInfo) override;
  void ReadArguments(ArgumentsDumpInfo& info);
  void ReadShaderTable(ShaderTableDumpInfo& info);
  void ReadShaderAccesses(ShaderAccessesDumpInfo& info);
};

} // namespace DirectX
} // namespace gits
