// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "pipelineStateExecuteIndirectDump.h"
#include "to_string/toStr.h"
#include "to_string/enumToStrAuto.h"
#include "log.h"

#include <algorithm>
#include <climits>
#include <cstring>
#include <iomanip>

namespace gits {
namespace DirectX {

namespace {

void DumpGpuAddress(std::ofstream& stream,
                    CapturePlayerGpuAddressService* gpuAddressService,
                    D3D12_GPU_VIRTUAL_ADDRESS address) {
  if (!address) {
    stream << "NULL";
    return;
  }
  CapturePlayerGpuAddressService::ResourceInfo* info =
      gpuAddressService ? gpuAddressService->GetResourceInfoByCaptureAddress(address) : nullptr;
  if (info) {
    stream << "O" << info->Key << " offset " << address - info->CaptureStart;
  } else {
    stream << "address 0x" << std::hex << address << std::dec << " NOT FOUND";
  }
}

void DumpConstant(std::ofstream& stream, UINT value) {
  stream << " 0x" << std::hex << std::setw(8) << std::setfill('0') << value << std::dec
         << std::setfill(' ');
}

void DumpCommandSignature(std::ofstream& stream, const ExecuteIndirectCommandSignature& signature) {
  const D3D12_COMMAND_SIGNATURE_DESC& desc = *signature.Desc->Value;
  stream << "CommandSignature O" << signature.Key << " ByteStride " << desc.ByteStride
         << " NodeMask 0x" << std::hex << desc.NodeMask << std::dec;
  if (signature.RootSignatureKey) {
    stream << " RootSignature O" << signature.RootSignatureKey;
  }
  stream << "\n";
  for (unsigned i = 0; i < desc.NumArgumentDescs; ++i) {
    const D3D12_INDIRECT_ARGUMENT_DESC& argument = desc.pArgumentDescs[i];
    stream << "\tArgument[" << i << "] " << toStr(argument.Type);
    switch (argument.Type) {
    case D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW:
      stream << " Slot " << argument.VertexBuffer.Slot;
      break;
    case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT:
      stream << " RootParameterIndex " << argument.Constant.RootParameterIndex
             << " DestOffsetIn32BitValues " << argument.Constant.DestOffsetIn32BitValues
             << " Num32BitValuesToSet " << argument.Constant.Num32BitValuesToSet;
      break;
    case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
      stream << " RootParameterIndex " << argument.ConstantBufferView.RootParameterIndex;
      break;
    case D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
      stream << " RootParameterIndex " << argument.ShaderResourceView.RootParameterIndex;
      break;
    case D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
      stream << " RootParameterIndex " << argument.UnorderedAccessView.RootParameterIndex;
      break;
    case D3D12_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT:
      stream << " RootParameterIndex " << argument.IncrementingConstant.RootParameterIndex
             << " DestOffsetIn32BitValues "
             << argument.IncrementingConstant.DestOffsetIn32BitValues;
      break;
    default:
      break;
    }
    stream << "\n";
  }
}

// Returns false if the arguments of the command exceed the data read from the argument buffer.
bool DumpCommandArguments(std::ofstream& stream,
                          const ExecuteIndirectState& state,
                          const D3D12_COMMAND_SIGNATURE_DESC& desc,
                          unsigned commandIndex) {
  const std::vector<uint8_t>& data = state.Arguments->Data;
  size_t offset = static_cast<size_t>(commandIndex) * desc.ByteStride;
  auto read = [&](auto& value) {
    if (offset + sizeof(value) > data.size()) {
      return false;
    }
    std::memcpy(&value, data.data() + offset, sizeof(value));
    offset += sizeof(value);
    return true;
  };
  auto dumpRootView = [&](D3D12_ROOT_PARAMETER_TYPE type, unsigned rootParameterIndex) {
    D3D12_GPU_VIRTUAL_ADDRESS address{};
    if (!read(address)) {
      return false;
    }
    stream << "\tBinding[" << rootParameterIndex << "] " << toStr(type) << " resource ";
    DumpGpuAddress(stream, state.GpuAddressService, address);
    stream << "\n";
    return true;
  };

  for (unsigned i = 0; i < desc.NumArgumentDescs; ++i) {
    const D3D12_INDIRECT_ARGUMENT_DESC& argument = desc.pArgumentDescs[i];
    switch (argument.Type) {
    case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW: {
      D3D12_DRAW_ARGUMENTS args{};
      if (!read(args)) {
        return false;
      }
      stream << "\tDrawInstanced(" << args.VertexCountPerInstance << ", " << args.InstanceCount
             << ", " << args.StartVertexLocation << ", " << args.StartInstanceLocation << ")\n";
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_DRAW_INDEXED: {
      D3D12_DRAW_INDEXED_ARGUMENTS args{};
      if (!read(args)) {
        return false;
      }
      stream << "\tDrawIndexedInstanced(" << args.IndexCountPerInstance << ", "
             << args.InstanceCount << ", " << args.StartIndexLocation << ", "
             << args.BaseVertexLocation << ", " << args.StartInstanceLocation << ")\n";
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH: {
      D3D12_DISPATCH_ARGUMENTS args{};
      if (!read(args)) {
        return false;
      }
      stream << "\tDispatch(" << args.ThreadGroupCountX << ", " << args.ThreadGroupCountY << ", "
             << args.ThreadGroupCountZ << ")\n";
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_MESH: {
      D3D12_DISPATCH_MESH_ARGUMENTS args{};
      if (!read(args)) {
        return false;
      }
      stream << "\tDispatchMesh(" << args.ThreadGroupCountX << ", " << args.ThreadGroupCountY
             << ", " << args.ThreadGroupCountZ << ")\n";
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW: {
      D3D12_VERTEX_BUFFER_VIEW args{};
      if (!read(args)) {
        return false;
      }
      stream << "\tVertexBuffer[" << argument.VertexBuffer.Slot << "] ";
      DumpGpuAddress(stream, state.GpuAddressService, args.BufferLocation);
      stream << " size " << args.SizeInBytes << " stride " << args.StrideInBytes << "\n";
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW: {
      D3D12_INDEX_BUFFER_VIEW args{};
      if (!read(args)) {
        return false;
      }
      stream << "\tIndexBuffer ";
      DumpGpuAddress(stream, state.GpuAddressService, args.BufferLocation);
      stream << " size " << args.SizeInBytes << " format " << toStr(args.Format) << "\n";
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT: {
      std::vector<UINT> values(argument.Constant.Num32BitValuesToSet);
      for (UINT& value : values) {
        if (!read(value)) {
          return false;
        }
      }
      stream << "\tBinding[" << argument.Constant.RootParameterIndex << "] "
             << toStr(D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) << " destOffset "
             << argument.Constant.DestOffsetIn32BitValues << " values";
      for (UINT value : values) {
        DumpConstant(stream, value);
      }
      stream << "\n";
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT: {
      // Takes no space in the argument buffer, the constant is set to the index of the command.
      stream << "\tBinding[" << argument.IncrementingConstant.RootParameterIndex << "] "
             << toStr(D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) << " destOffset "
             << argument.IncrementingConstant.DestOffsetIn32BitValues << " values";
      DumpConstant(stream, commandIndex);
      stream << "\n";
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW: {
      if (!dumpRootView(D3D12_ROOT_PARAMETER_TYPE_CBV,
                        argument.ConstantBufferView.RootParameterIndex)) {
        return false;
      }
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW: {
      if (!dumpRootView(D3D12_ROOT_PARAMETER_TYPE_SRV,
                        argument.ShaderResourceView.RootParameterIndex)) {
        return false;
      }
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW: {
      if (!dumpRootView(D3D12_ROOT_PARAMETER_TYPE_UAV,
                        argument.UnorderedAccessView.RootParameterIndex)) {
        return false;
      }
      break;
    }
    default:
      // The size of the argument is not known, so the following ones can't be located.
      stream << "\t" << toStr(argument.Type) << " not supported, remaining arguments skipped\n";
      return true;
    }
  }
  return true;
}

} // namespace

void DumpExecuteIndirect(std::ofstream& stream, const ExecuteIndirectState& state) {
  const ExecuteIndirectCommandSignature& signature = *state.CommandSignature;
  const D3D12_COMMAND_SIGNATURE_DESC& desc = *signature.Desc->Value;
  const ExecuteIndirectArguments* arguments =
      state.Arguments && state.Arguments->Ready ? state.Arguments.get() : nullptr;

  stream << state.Key << " ExecuteIndirect(O" << signature.Key << ", " << state.MaxCommandCount
         << ", O" << state.ArgumentBufferKey << ", " << state.ArgumentBufferOffset << ", O"
         << state.CountBufferKey << ", " << state.CountBufferOffset << ")\n";

  stream << "\n";
  DumpCommandSignature(stream, signature);
  stream << "ArgumentBuffer O" << state.ArgumentBufferKey << " offset "
         << state.ArgumentBufferOffset << "\n";
  if (state.CountBufferKey) {
    stream << "CountBuffer O" << state.CountBufferKey << " offset " << state.CountBufferOffset;
    if (arguments && arguments->CountBufferValue.has_value()) {
      stream << " value " << arguments->CountBufferValue.value();
    }
    stream << "\n";
  }
  if (!arguments) {
    stream << "Arguments not available\n";
    return;
  }
  stream << "CommandCount " << arguments->CommandCount << "\n";

  stream << "\n";
  for (unsigned i = 0; i < arguments->CommandCount; ++i) {
    stream << "Command[" << i << "]\n";
    if (!DumpCommandArguments(stream, state, desc, i)) {
      stream << "\tArguments exceed the argument buffer\n";
      break;
    }
  }
}

PipelineStateExecuteIndirectDump::~PipelineStateExecuteIndirectDump() {
  WaitUntilDumped();
}

std::shared_ptr<ExecuteIndirectArguments> PipelineStateExecuteIndirectDump::StageArguments(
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

void PipelineStateExecuteIndirectDump::DumpStagedResource(DumpInfo& dumpInfo) {
  ArgumentsDumpInfo& info = static_cast<ArgumentsDumpInfo&>(dumpInfo);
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

} // namespace DirectX
} // namespace gits
