// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "pipelineStateBufferReadback.h"
#include "log.h"

#include <algorithm>
#include <climits>
#include <cstring>

namespace gits {
namespace DirectX {

PipelineStateBufferReadback::~PipelineStateBufferReadback() {
  WaitUntilDumped();
}

std::shared_ptr<ExecuteIndirectArguments> PipelineStateBufferReadback::StageArguments(
    ID3D12GraphicsCommandList* commandList,
    unsigned byteStride,
    unsigned maxCommandCount,
    ID3D12Resource* argumentBuffer,
    UINT64 argumentBufferOffset,
    BarrierState argumentBufferState,
    ID3D12Resource* countBuffer,
    UINT64 countBufferOffset,
    BarrierState countBufferState) {
  auto arguments = std::make_shared<ExecuteIndirectArguments>();

  UINT64 size = static_cast<UINT64>(byteStride) * maxCommandCount;
  if (!size) {
    arguments->Ready = true;
    return arguments;
  }
  // Offsets and sizes of dumped buffer regions are 32-bit.
  UINT64 argumentBufferWidth = argumentBuffer->GetDesc().Width;
  if (argumentBufferOffset >= argumentBufferWidth || argumentBufferOffset > UINT_MAX) {
    return {};
  }
  size = std::min(size, argumentBufferWidth - argumentBufferOffset);
  if (size > UINT_MAX) {
    return {};
  }
  if (countBuffer) {
    if (countBufferOffset > UINT_MAX ||
        countBufferOffset + sizeof(unsigned) > countBuffer->GetDesc().Width) {
      return {};
    }
  }

  ArgumentsDumpInfo* dumpInfo = new ArgumentsDumpInfo();
  dumpInfo->Offset = static_cast<unsigned>(argumentBufferOffset);
  dumpInfo->Size = static_cast<unsigned>(size);
  dumpInfo->ByteStride = byteStride;
  dumpInfo->MaxCommandCount = maxCommandCount;
  dumpInfo->Arguments = arguments;
  if (countBuffer) {
    dumpInfo->CountDumpInfo.Offset = static_cast<unsigned>(countBufferOffset);
    dumpInfo->CountDumpInfo.Size = sizeof(unsigned);
  }

  StageResource(commandList, argumentBuffer, argumentBufferState, *dumpInfo);
  if (countBuffer) {
    StageResource(commandList, countBuffer, countBufferState, dumpInfo->CountDumpInfo, true);
  }
  return arguments;
}

std::shared_ptr<ShaderTableContent> PipelineStateBufferReadback::StageShaderTable(
    ID3D12GraphicsCommandList* commandList,
    ID3D12Resource* buffer,
    UINT64 offset,
    UINT64 size,
    BarrierState bufferState) {
  auto content = std::make_shared<ShaderTableContent>();
  if (!size) {
    content->Ready = true;
    return content;
  }
  // Offsets and sizes of dumped buffer regions are 32-bit.
  UINT64 bufferWidth = buffer->GetDesc().Width;
  if (offset >= bufferWidth || offset > UINT_MAX) {
    return {};
  }
  size = std::min(size, bufferWidth - offset);
  if (size > UINT_MAX) {
    return {};
  }

  ShaderTableDumpInfo* dumpInfo = new ShaderTableDumpInfo();
  dumpInfo->Offset = static_cast<unsigned>(offset);
  dumpInfo->Size = static_cast<unsigned>(size);
  dumpInfo->Content = content;

  StageResource(commandList, buffer, bufferState, *dumpInfo);
  return content;
}

void PipelineStateBufferReadback::StageShaderAccesses(
    ID3D12GraphicsCommandList* commandList,
    ID3D12Resource* buffer,
    BarrierState bufferState,
    std::shared_ptr<ShaderAccesses> accesses,
    std::vector<Microsoft::WRL::ComPtr<IUnknown>> keepAlive) {
  ShaderAccessesDumpInfo* dumpInfo = new ShaderAccessesDumpInfo();
  dumpInfo->Size = accesses->BufferSize;
  dumpInfo->Buffer = buffer;
  dumpInfo->KeepAlive = std::move(keepAlive);
  dumpInfo->Accesses = std::move(accesses);

  StageResource(commandList, buffer, bufferState, *dumpInfo);
}

void PipelineStateBufferReadback::DumpStagedResource(DumpInfo& dumpInfo) {
  if (ArgumentsDumpInfo* arguments = dynamic_cast<ArgumentsDumpInfo*>(&dumpInfo)) {
    ReadArguments(*arguments);
  } else if (ShaderTableDumpInfo* shaderTable = dynamic_cast<ShaderTableDumpInfo*>(&dumpInfo)) {
    ReadShaderTable(*shaderTable);
  } else if (ShaderAccessesDumpInfo* accesses = dynamic_cast<ShaderAccessesDumpInfo*>(&dumpInfo)) {
    ReadShaderAccesses(*accesses);
  }
}

void PipelineStateBufferReadback::ReadArguments(ArgumentsDumpInfo& info) {
  ExecuteIndirectArguments& arguments = *info.Arguments;

  unsigned commandCount = info.MaxCommandCount;
  if (info.CountDumpInfo.StagingBuffer) {
    void* data{};
    HRESULT hr = info.CountDumpInfo.StagingBuffer->Map(0, nullptr, &data);
    if (hr != S_OK) {
      LOG_ERROR << "PipelineStateDump - Map of ExecuteIndirect count buffer failed 0x" << std::hex
                << hr << std::dec;
      return;
    }
    unsigned countBufferValue{};
    std::memcpy(&countBufferValue, data, sizeof(countBufferValue));
    info.CountDumpInfo.StagingBuffer->Unmap(0, nullptr);
    arguments.CountBufferValue = countBufferValue;
    commandCount = std::min(commandCount, countBufferValue);
  }
  arguments.CommandCount = commandCount;

  size_t size = static_cast<size_t>(
      std::min<UINT64>(static_cast<UINT64>(commandCount) * info.ByteStride, info.Size));
  if (size) {
    void* data{};
    HRESULT hr = info.StagingBuffer->Map(0, nullptr, &data);
    if (hr != S_OK) {
      LOG_ERROR << "PipelineStateDump - Map of ExecuteIndirect argument buffer failed 0x"
                << std::hex << hr << std::dec;
      return;
    }
    const uint8_t* bytes = static_cast<const uint8_t*>(data);
    arguments.Data.assign(bytes, bytes + size);
    info.StagingBuffer->Unmap(0, nullptr);
  }
  arguments.Ready = true;
}

void PipelineStateBufferReadback::ReadShaderTable(ShaderTableDumpInfo& info) {
  void* data{};
  HRESULT hr = info.StagingBuffer->Map(0, nullptr, &data);
  if (hr != S_OK) {
    LOG_ERROR << "PipelineStateDump - Map of DispatchRays shader table failed 0x" << std::hex << hr
              << std::dec;
    return;
  }
  const uint8_t* bytes = static_cast<const uint8_t*>(data);
  info.Content->Data.assign(bytes, bytes + info.Size);
  info.StagingBuffer->Unmap(0, nullptr);
  info.Content->Ready = true;
}

void PipelineStateBufferReadback::ReadShaderAccesses(ShaderAccessesDumpInfo& info) {
  void* data{};
  HRESULT hr = info.StagingBuffer->Map(0, nullptr, &data);
  if (hr != S_OK) {
    LOG_ERROR << "PipelineStateDump - Map of the buffer of instrumented shaders failed 0x"
              << std::hex << hr << std::dec;
    return;
  }
  info.Accesses->Data.resize(info.Size / sizeof(uint32_t));
  std::memcpy(info.Accesses->Data.data(), data, info.Accesses->Data.size() * sizeof(uint32_t));
  info.StagingBuffer->Unmap(0, nullptr);
  // Not kept along with the content until all the commands of the execution are read back
  info.StagingBuffer.Reset();
  info.Accesses->Ready = true;
}

} // namespace DirectX
} // namespace gits
