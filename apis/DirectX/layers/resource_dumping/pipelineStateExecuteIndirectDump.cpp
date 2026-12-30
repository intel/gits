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

#include <cstring>
#include <iomanip>

namespace gits {
namespace DirectX {

void DumpCaptureGpuAddress(std::ofstream& stream,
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

namespace {

void DumpConstants(std::ofstream& stream, const std::vector<UINT>& values) {
  stream << " values [";
  for (size_t i = 0; i < values.size(); ++i) {
    if (i) {
      stream << ", ";
    }
    stream << "0x" << std::hex << std::setw(8) << std::setfill('0') << values[i] << std::dec
           << std::setfill(' ');
  }
  stream << "]";
}

void DumpShaderTableRange(std::ofstream& stream,
                          const ExecuteIndirectState& state,
                          const char* name,
                          D3D12_GPU_VIRTUAL_ADDRESS startAddress,
                          UINT64 sizeInBytes,
                          std::optional<UINT64> strideInBytes = std::nullopt) {
  stream << "\t" << name << " ";
  DumpCaptureGpuAddress(stream, state.GpuAddressService, startAddress);
  if (startAddress) {
    stream << " size " << sizeInBytes;
    if (strideInBytes) {
      stream << " stride " << *strideInBytes;
    }
  }
  stream << "\n";
}

bool HasSameShaderTables(const D3D12_DISPATCH_RAYS_DESC& first,
                         const D3D12_DISPATCH_RAYS_DESC& second) {
  auto same = [](const D3D12_GPU_VIRTUAL_ADDRESS_RANGE_AND_STRIDE& a,
                 const D3D12_GPU_VIRTUAL_ADDRESS_RANGE_AND_STRIDE& b) {
    return a.StartAddress == b.StartAddress && a.SizeInBytes == b.SizeInBytes &&
           a.StrideInBytes == b.StrideInBytes;
  };
  return first.RayGenerationShaderRecord.StartAddress ==
             second.RayGenerationShaderRecord.StartAddress &&
         first.RayGenerationShaderRecord.SizeInBytes ==
             second.RayGenerationShaderRecord.SizeInBytes &&
         same(first.MissShaderTable, second.MissShaderTable) &&
         same(first.HitGroupTable, second.HitGroupTable) &&
         same(first.CallableShaderTable, second.CallableShaderTable);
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
    DumpCaptureGpuAddress(stream, state.GpuAddressService, address);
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
    case D3D12_INDIRECT_ARGUMENT_TYPE_DISPATCH_RAYS: {
      D3D12_DISPATCH_RAYS_DESC args{};
      if (!read(args)) {
        return false;
      }
      stream << "\tDispatchRays(" << args.Width << ", " << args.Height << ", " << args.Depth
             << ")\n";
      DumpShaderTableRange(stream, state, "RayGenerationShaderRecord",
                           args.RayGenerationShaderRecord.StartAddress,
                           args.RayGenerationShaderRecord.SizeInBytes);
      DumpShaderTableRange(stream, state, "MissShaderTable", args.MissShaderTable.StartAddress,
                           args.MissShaderTable.SizeInBytes, args.MissShaderTable.StrideInBytes);
      DumpShaderTableRange(stream, state, "HitGroupTable", args.HitGroupTable.StartAddress,
                           args.HitGroupTable.SizeInBytes, args.HitGroupTable.StrideInBytes);
      DumpShaderTableRange(
          stream, state, "CallableShaderTable", args.CallableShaderTable.StartAddress,
          args.CallableShaderTable.SizeInBytes, args.CallableShaderTable.StrideInBytes);
      // Records are dumped only for the shader tables the stream holds for the command.
      if (state.DispatchRays && !HasSameShaderTables(args, *state.DispatchRays)) {
        stream << "\tShader tables differ from the dumped ones\n";
      }
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_VERTEX_BUFFER_VIEW: {
      D3D12_VERTEX_BUFFER_VIEW args{};
      if (!read(args)) {
        return false;
      }
      stream << "\tVertexBuffer[" << argument.VertexBuffer.Slot << "] ";
      DumpCaptureGpuAddress(stream, state.GpuAddressService, args.BufferLocation);
      stream << " size " << args.SizeInBytes << " stride " << args.StrideInBytes << "\n";
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_INDEX_BUFFER_VIEW: {
      D3D12_INDEX_BUFFER_VIEW args{};
      if (!read(args)) {
        return false;
      }
      stream << "\tIndexBuffer ";
      DumpCaptureGpuAddress(stream, state.GpuAddressService, args.BufferLocation);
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
             << argument.Constant.DestOffsetIn32BitValues;
      DumpConstants(stream, values);
      stream << "\n";
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT: {
      // Takes no space in the argument buffer, the constant is set to the index of the command.
      stream << "\tBinding[" << argument.IncrementingConstant.RootParameterIndex << "] "
             << toStr(D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) << " destOffset "
             << argument.IncrementingConstant.DestOffsetIn32BitValues;
      DumpConstants(stream, {commandIndex});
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

} // namespace DirectX
} // namespace gits
