// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "pipelineStateDispatchRaysDump.h"
#include "pipelineStateExecuteIndirectDump.h"
#include "to_string/toStr.h"
#include "to_string/enumToStrAuto.h"

#include <algorithm>
#include <cstring>
#include <iomanip>
#include <optional>
#include <unordered_set>

namespace gits {
namespace DirectX {

namespace {

struct DumpContext {
  const DispatchRaysState& State;
  const StateObjectTracker::StateObject* StateObject{};
  // The state object, the state object it was grown from and its collections
  std::unordered_set<ObjectKey> StateObjectKeys;
  PipelineBindingState& BindingState;
  const PipelineShaderBindings* UsedBindings{};
  // Set if the accesses of the shaders are recorded
  const ShaderAccesses* Accesses{};
};

void DumpHex(std::ofstream& stream, UINT64 value, unsigned width) {
  stream << "0x" << std::hex << std::setw(width) << std::setfill('0') << value << std::dec
         << std::setfill(' ');
}

bool IsZero(const uint8_t* data, size_t size) {
  return std::all_of(data, data + size, [](uint8_t byte) { return byte == 0; });
}

struct DescriptorLocation {
  ObjectKey HeapKey{};
  unsigned Index{};
};

std::optional<DescriptorLocation> FindDescriptor(CapturePlayerDescriptorHandleService* service,
                                                 UINT64 handle,
                                                 bool samplerHeapFirst) {
  if (!service) {
    return std::nullopt;
  }
  auto find = [&](bool samplerHeap) -> std::optional<DescriptorLocation> {
    CapturePlayerDescriptorHandleService::DescriptorHeapInfo* info =
        samplerHeap ? service->GetSamplerDescriptorHeapInfoByCaptureHandle(handle)
                    : service->GetViewDescriptorHeapInfoByCaptureHandle(handle);
    unsigned increment =
        samplerHeap ? service->SamplerHeapIncrement() : service->ViewHeapIncrement();
    if (!info || !increment) {
      return std::nullopt;
    }
    return DescriptorLocation{info->Key,
                              static_cast<unsigned>((handle - info->CaptureStart) / increment)};
  };
  std::optional<DescriptorLocation> location = find(samplerHeapFirst);
  return location ? location : find(!samplerHeapFirst);
}

// Access through a local root argument that is not a descriptor table. All the shader records
// share the register, so the access is of any of them.
void DumpLocalRootArgumentAccess(std::ofstream& stream,
                                 const DumpContext& context,
                                 D3D12_DESCRIPTOR_RANGE_TYPE type,
                                 unsigned space,
                                 unsigned shaderRegister) {
  if (!context.Accesses) {
    return;
  }
  ShaderAccess access =
      context.Accesses->GetAccess(D3D12_SHADER_VISIBILITY_ALL, type, space, shaderRegister);
  if (access) {
    stream << " " << context.Accesses->ToString(access, true);
  } else if (!context.Accesses->GetUntrackedStages(D3D12_SHADER_VISIBILITY_ALL)) {
    stream << " not accessed by any shader record";
  }
}

// Local root arguments follow the shader identifier in root parameter order. Root constants take
// 4 bytes each, root descriptors and descriptor tables take 8 bytes and are 8-byte aligned.
void DumpLocalRootArguments(std::ofstream& stream,
                            DumpContext& context,
                            const D3D12_ROOT_SIGNATURE_DESC2& desc,
                            const uint8_t* arguments,
                            size_t size) {
  size_t offset = 0;
  auto read = [&](auto& value) {
    if (offset + sizeof(value) > size) {
      return false;
    }
    std::memcpy(&value, arguments + offset, sizeof(value));
    offset += sizeof(value);
    return true;
  };
  auto exceeded = [&stream]() { stream << "\t\tLocal root arguments exceed the shader record\n"; };

  for (unsigned parameterIndex = 0; parameterIndex < desc.NumParameters; ++parameterIndex) {
    const D3D12_ROOT_PARAMETER1& parameter = desc.pParameters[parameterIndex];
    const bool used = !context.UsedBindings ||
                      PipelineBindingState::IsParameterUsed(parameter, *context.UsedBindings);

    if (parameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
      std::vector<UINT> values(parameter.Constants.Num32BitValues);
      for (UINT& value : values) {
        if (!read(value)) {
          exceeded();
          return;
        }
      }
      if (used) {
        stream << "\t\tBinding[" << parameterIndex << "] " << toStr(parameter.ParameterType)
               << " values [";
        for (size_t i = 0; i < values.size(); ++i) {
          if (i) {
            stream << ", ";
          }
          DumpHex(stream, values[i], 8);
        }
        stream << "]";
        DumpLocalRootArgumentAccess(stream, context, D3D12_DESCRIPTOR_RANGE_TYPE_CBV,
                                    parameter.Constants.RegisterSpace,
                                    parameter.Constants.ShaderRegister);
        stream << "\n";
      }
      continue;
    }

    offset = (offset + sizeof(UINT64) - 1) / sizeof(UINT64) * sizeof(UINT64);
    UINT64 value{};
    if (!read(value)) {
      exceeded();
      return;
    }
    if (!used) {
      continue;
    }
    stream << "\t\tBinding[" << parameterIndex << "] " << toStr(parameter.ParameterType);
    if (parameter.ParameterType != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
      if (PipelineBindingState::IsAccelerationStructure(parameter, context.UsedBindings)) {
        stream << " TLAS";
      }
      stream << " resource ";
      DumpCaptureGpuAddress(stream, context.State.GpuAddressService, value);
      D3D12_DESCRIPTOR_RANGE_TYPE type = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
      if (parameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_SRV) {
        type = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
      } else if (parameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_UAV) {
        type = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
      }
      DumpLocalRootArgumentAccess(stream, context, type, parameter.Descriptor.RegisterSpace,
                                  parameter.Descriptor.ShaderRegister);
      stream << "\n";
      continue;
    }
    if (!value) {
      stream << " NULL\n";
      continue;
    }
    const D3D12_ROOT_DESCRIPTOR_TABLE1& table = parameter.DescriptorTable;
    const bool samplers = table.NumDescriptorRanges && table.pDescriptorRanges[0].RangeType ==
                                                           D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
    std::optional<DescriptorLocation> descriptor =
        FindDescriptor(context.State.DescriptorHandleService, value, samplers);
    if (!descriptor) {
      stream << " descriptor handle ";
      DumpHex(stream, value, 16);
      stream << " NOT FOUND\n";
      continue;
    }
    stream << " descriptorHeap O" << descriptor->HeapKey << " baseIndex " << descriptor->Index
           << "\n";
    context.BindingState.DumpDescriptorTable(stream, parameter, descriptor->HeapKey,
                                             descriptor->Index, context.UsedBindings, "\t\t\t",
                                             context.Accesses, true);
  }
}

// The layout of the local root arguments is not known, so their 8-byte slots are dumped with
// what the values could refer to.
void DumpLocalRootArgumentSlots(std::ofstream& stream,
                                DumpContext& context,
                                const uint8_t* arguments,
                                size_t size) {
  for (size_t offset = 0; offset + sizeof(UINT64) <= size; offset += sizeof(UINT64)) {
    UINT64 value{};
    std::memcpy(&value, arguments + offset, sizeof(value));
    if (!value) {
      continue;
    }
    stream << "\t\tSlot[" << offset / sizeof(UINT64) << "] ";
    DumpHex(stream, value, 16);
    CapturePlayerGpuAddressService::ResourceInfo* resourceInfo =
        context.State.GpuAddressService
            ? context.State.GpuAddressService->GetResourceInfoByCaptureAddress(value)
            : nullptr;
    if (resourceInfo) {
      stream << " resource O" << resourceInfo->Key << " offset "
             << value - resourceInfo->CaptureStart;
    }
    std::optional<DescriptorLocation> descriptor =
        FindDescriptor(context.State.DescriptorHandleService, value, false);
    if (descriptor) {
      stream << " descriptorHeap O" << descriptor->HeapKey << " index " << descriptor->Index;
    }
    stream << "\n";
  }
}

void DumpShaderRecord(std::ofstream& stream,
                      DumpContext& context,
                      UINT64 recordIndex,
                      const uint8_t* record,
                      size_t recordSize) {
  StateObjectTracker::ShaderIdentifier identifier;
  std::memcpy(identifier.data(), record, identifier.size());

  stream << "\tRecord[" << recordIndex << "] ";
  if (IsZero(identifier.data(), identifier.size())) {
    stream << "NULL\n";
    return;
  }
  std::optional<std::wstring> exportName =
      context.State.StateObjects
          ? context.State.StateObjects->GetExportName(identifier, context.StateObjectKeys)
          : std::nullopt;
  if (exportName) {
    stream << toStr(exportName->c_str()) << "\n";
  } else {
    stream << "shader identifier 0x" << std::hex << std::setfill('0');
    for (uint8_t byte : identifier) {
      stream << std::setw(2) << static_cast<unsigned>(byte);
    }
    stream << std::dec << std::setfill(' ') << " NOT FOUND\n";
  }

  StateObjectTracker::LocalRootSignature signature{ObjectKey{}, false};
  if (exportName && context.StateObject) {
    signature = context.StateObject->GetLocalRootSignature(*exportName);
  }
  const D3D12_ROOT_SIGNATURE_DESC2* signatureDesc{};
  if (signature.Known && signature.Key && context.State.RootSignatures) {
    auto it = context.State.RootSignatures->find(signature.Key);
    if (it != context.State.RootSignatures->end()) {
      signatureDesc = it->second;
    }
  }

  const uint8_t* arguments = record + identifier.size();
  const size_t argumentsSize = recordSize - identifier.size();
  if (signatureDesc) {
    stream << "\t\tLocalRootSignature O" << signature.Key << "\n";
    DumpLocalRootArguments(stream, context, *signatureDesc, arguments, argumentsSize);
    return;
  }

  if (signature.Known && !signature.Key) {
    // No local root signature in the state object description, one may still be declared in a
    // DXIL library.
    if (IsZero(arguments, argumentsSize)) {
      return;
    }
    stream << "\t\tLocalRootSignature not found in the state object description\n";
  } else if (signature.Key) {
    stream << "\t\tLocalRootSignature O" << signature.Key << " description not available\n";
  } else {
    stream << "\t\tLocalRootSignature unknown\n";
  }
  DumpLocalRootArgumentSlots(stream, context, arguments, argumentsSize);
}

void DumpShaderTable(std::ofstream& stream,
                     DumpContext& context,
                     const char* name,
                     const ShaderTable& table,
                     bool hasStride) {
  stream << name;
  if (!table.StartAddress) {
    stream << " NULL\n";
    return;
  }
  if (table.BufferKey) {
    stream << " O" << table.BufferKey << " offset " << table.BufferOffset;
  } else {
    stream << " address 0x" << std::hex << table.StartAddress << std::dec << " NOT FOUND";
  }
  stream << " size " << table.SizeInBytes;
  if (hasStride) {
    stream << " stride " << table.StrideInBytes;
  }
  stream << "\n";

  const UINT64 stride = table.StrideInBytes ? table.StrideInBytes : table.SizeInBytes;
  const UINT64 recordCount = stride ? table.SizeInBytes / stride : 0;
  if (!recordCount) {
    return;
  }
  if (!table.Content || !table.Content->Ready) {
    stream << "\tRecords not available\n";
    return;
  }
  if (stride < D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES) {
    stream << "\tRecords are smaller than a shader identifier\n";
    return;
  }
  const std::vector<uint8_t>& data = table.Content->Data;
  for (UINT64 i = 0; i < recordCount; ++i) {
    if ((i + 1) * stride > data.size()) {
      stream << "\tRecords exceed the shader table buffer\n";
      break;
    }
    DumpShaderRecord(stream, context, i, data.data() + i * stride, static_cast<size_t>(stride));
  }
}

} // namespace

void DumpDispatchRays(std::ofstream& stream, const DispatchRaysState& state) {
  stream << state.Key << " DispatchRays(" << state.Width << ", " << state.Height << ", "
         << state.Depth << ")\n";
}

void DumpShaderTables(std::ofstream& stream,
                      const DispatchRaysState& state,
                      const StateObjectTracker::StateObject* stateObject,
                      PipelineBindingState& bindingState,
                      const PipelineShaderBindings* usedBindings,
                      const ShaderAccesses* accesses) {
  if (!state.ShaderTablesAvailable) {
    stream << "Shader tables not available\n";
    return;
  }
  DumpContext context{state, stateObject, {}, bindingState, usedBindings};
  if (accesses && accesses->IsAvailable()) {
    context.Accesses = accesses;
    stream << "Accesses through local root arguments are recorded for all the shader records "
              "together\n";
  }
  if (stateObject) {
    stateObject->Visit([&context](const StateObjectTracker::StateObject& visited) {
      context.StateObjectKeys.insert(visited.Key);
    });
  }
  DumpShaderTable(stream, context, "RayGenerationShaderRecord", state.RayGenerationShaderRecord,
                  false);
  DumpShaderTable(stream, context, "MissShaderTable", state.MissShaderTable, true);
  DumpShaderTable(stream, context, "HitGroupTable", state.HitGroupTable, true);
  DumpShaderTable(stream, context, "CallableShaderTable", state.CallableShaderTable, true);
}

} // namespace DirectX
} // namespace gits
