// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "pipelineBindingState.h"
#include "arguments.h"
#include "to_string/enumToStrAuto.h"
#include "log.h"

#include <algorithm>
#include <iomanip>
#include <unordered_set>

namespace gits {
namespace DirectX {

namespace {

// Returns false for an argument of ExecuteIndirect that sets no root argument
bool GetRootParameterIndex(const D3D12_INDIRECT_ARGUMENT_DESC& argument, unsigned& parameterIndex) {
  switch (argument.Type) {
  case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT:
    parameterIndex = argument.Constant.RootParameterIndex;
    return true;
  case D3D12_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT:
    parameterIndex = argument.IncrementingConstant.RootParameterIndex;
    return true;
  case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
    parameterIndex = argument.ConstantBufferView.RootParameterIndex;
    return true;
  case D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
    parameterIndex = argument.ShaderResourceView.RootParameterIndex;
    return true;
  case D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
    parameterIndex = argument.UnorderedAccessView.RootParameterIndex;
    return true;
  default:
    return false;
  }
}

// Tells which constants of a root parameter are set by the arguments of ExecuteIndirect
std::vector<bool> GetIndirectConstants(const D3D12_COMMAND_SIGNATURE_DESC& commandSignature,
                                       unsigned parameterIndex,
                                       unsigned num32BitValues) {
  std::vector<bool> indirectConstants(num32BitValues);
  auto set = [&indirectConstants](size_t offset, size_t size) {
    for (size_t i = offset; i < offset + size && i < indirectConstants.size(); ++i) {
      indirectConstants[i] = true;
    }
  };
  for (unsigned i = 0; i < commandSignature.NumArgumentDescs; ++i) {
    const D3D12_INDIRECT_ARGUMENT_DESC& argument = commandSignature.pArgumentDescs[i];
    if (argument.Type == D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT &&
        argument.Constant.RootParameterIndex == parameterIndex) {
      set(argument.Constant.DestOffsetIn32BitValues, argument.Constant.Num32BitValuesToSet);
    } else if (argument.Type == D3D12_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT &&
               argument.IncrementingConstant.RootParameterIndex == parameterIndex) {
      set(argument.IncrementingConstant.DestOffsetIn32BitValues, 1);
    }
  }
  return indirectConstants;
}

} // namespace

void PipelineBindingState::Reset() {
  m_RootSignatureDesc = nullptr;
  m_Bindings.clear();
}

void PipelineBindingState::SetRootSignature(D3D12_ROOT_SIGNATURE_DESC2* desc) {
  m_RootSignatureDesc = desc;
}

void PipelineBindingState::SetDescriptorTable(unsigned parameterIndex,
                                              ObjectKey descriptorHeapKey,
                                              unsigned descriptorHeapIndex,
                                              D3D12_GPU_DESCRIPTOR_HANDLE baseDescriptor) {
  Binding& binding = m_Bindings[parameterIndex];
  binding.Type = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  binding.DescriptorTable.DescriptorHeapKey = descriptorHeapKey;
  binding.DescriptorTable.DescriptorHeapIndex = descriptorHeapIndex;
  binding.BaseDescriptor = baseDescriptor;
}

void PipelineBindingState::SetConstantValues(Binding& binding,
                                             const unsigned* data,
                                             unsigned offset,
                                             unsigned size) {
  if (binding.Type != D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
    binding.Constants.clear();
    binding.ConstantsSet.clear();
  }
  binding.Type = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
  if (!data || !size) {
    return;
  }
  const size_t end = static_cast<size_t>(offset) + size;
  if (end > binding.Constants.size()) {
    binding.Constants.resize(end);
    binding.ConstantsSet.resize(end, false);
  }
  std::copy_n(data, size, binding.Constants.begin() + offset);
  std::fill_n(binding.ConstantsSet.begin() + offset, size, true);
}

void PipelineBindingState::SetConstant(unsigned parameterIndex, unsigned data, unsigned offset) {
  SetConstantValues(m_Bindings[parameterIndex], &data, offset, 1);
}

void PipelineBindingState::SetConstants(unsigned parameterIndex,
                                        unsigned* data,
                                        unsigned offset,
                                        unsigned size) {
  SetConstantValues(m_Bindings[parameterIndex], data, offset, size);
}

void PipelineBindingState::SetConstantBufferView(unsigned parameterIndex,
                                                 ObjectKey resourceKey,
                                                 unsigned resourceOffset,
                                                 D3D12_GPU_VIRTUAL_ADDRESS bufferLocation) {
  Binding& binding = m_Bindings[parameterIndex];
  binding.Type = D3D12_ROOT_PARAMETER_TYPE_CBV;
  binding.Descriptor.ResourceKey = resourceKey;
  binding.Descriptor.ResourceOffset = resourceOffset;
  binding.BufferLocation = bufferLocation;
}

void PipelineBindingState::SetUnorderedAccessView(unsigned parameterIndex,
                                                  ObjectKey resourceKey,
                                                  unsigned resourceOffset,
                                                  D3D12_GPU_VIRTUAL_ADDRESS bufferLocation) {
  Binding& binding = m_Bindings[parameterIndex];
  binding.Type = D3D12_ROOT_PARAMETER_TYPE_UAV;
  binding.Descriptor.ResourceKey = resourceKey;
  binding.Descriptor.ResourceOffset = resourceOffset;
  binding.BufferLocation = bufferLocation;
}

void PipelineBindingState::SetShaderResourceView(unsigned parameterIndex,
                                                 ObjectKey resourceKey,
                                                 unsigned resourceOffset,
                                                 D3D12_GPU_VIRTUAL_ADDRESS bufferLocation) {
  Binding& binding = m_Bindings[parameterIndex];
  binding.Type = D3D12_ROOT_PARAMETER_TYPE_SRV;
  binding.Descriptor.ResourceKey = resourceKey;
  binding.Descriptor.ResourceOffset = resourceOffset;
  binding.BufferLocation = bufferLocation;
}

void PipelineBindingState::Apply(ID3D12GraphicsCommandList* commandList, bool compute) const {
  if (!m_RootSignatureDesc) {
    return;
  }
  for (const auto& [parameterIndex, binding] : m_Bindings) {
    // Arguments set for a parameter of another type are invalid for the root signature
    if (parameterIndex >= m_RootSignatureDesc->NumParameters ||
        m_RootSignatureDesc->pParameters[parameterIndex].ParameterType != binding.Type) {
      continue;
    }
    switch (binding.Type) {
    case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE:
      if (compute) {
        commandList->SetComputeRootDescriptorTable(parameterIndex, binding.BaseDescriptor);
      } else {
        commandList->SetGraphicsRootDescriptorTable(parameterIndex, binding.BaseDescriptor);
      }
      break;
    case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS: {
      // Contiguous ranges are set, so that constants never set stay untouched
      unsigned offset = 0;
      const unsigned size = static_cast<unsigned>(binding.Constants.size());
      while (offset < size) {
        if (!binding.ConstantsSet[offset]) {
          ++offset;
          continue;
        }
        const unsigned start = offset;
        while (offset < size && binding.ConstantsSet[offset]) {
          ++offset;
        }
        if (compute) {
          commandList->SetComputeRoot32BitConstants(parameterIndex, offset - start,
                                                    binding.Constants.data() + start, start);
        } else {
          commandList->SetGraphicsRoot32BitConstants(parameterIndex, offset - start,
                                                     binding.Constants.data() + start, start);
        }
      }
    } break;
    case D3D12_ROOT_PARAMETER_TYPE_CBV:
      if (compute) {
        commandList->SetComputeRootConstantBufferView(parameterIndex, binding.BufferLocation);
      } else {
        commandList->SetGraphicsRootConstantBufferView(parameterIndex, binding.BufferLocation);
      }
      break;
    case D3D12_ROOT_PARAMETER_TYPE_SRV:
      if (compute) {
        commandList->SetComputeRootShaderResourceView(parameterIndex, binding.BufferLocation);
      } else {
        commandList->SetGraphicsRootShaderResourceView(parameterIndex, binding.BufferLocation);
      }
      break;
    case D3D12_ROOT_PARAMETER_TYPE_UAV:
      if (compute) {
        commandList->SetComputeRootUnorderedAccessView(parameterIndex, binding.BufferLocation);
      } else {
        commandList->SetGraphicsRootUnorderedAccessView(parameterIndex, binding.BufferLocation);
      }
      break;
    default:
      break;
    }
  }
}

void PipelineBindingState::ResetIndirectArguments(
    const D3D12_COMMAND_SIGNATURE_DESC& commandSignature) {
  for (unsigned i = 0; i < commandSignature.NumArgumentDescs; ++i) {
    const D3D12_INDIRECT_ARGUMENT_DESC& argument = commandSignature.pArgumentDescs[i];
    switch (argument.Type) {
    case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT: {
      const std::vector<unsigned> zeroes(argument.Constant.Num32BitValuesToSet);
      SetConstantValues(m_Bindings[argument.Constant.RootParameterIndex], zeroes.data(),
                        argument.Constant.DestOffsetIn32BitValues,
                        argument.Constant.Num32BitValuesToSet);
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_INCREMENTING_CONSTANT: {
      const unsigned zero = 0;
      SetConstantValues(m_Bindings[argument.IncrementingConstant.RootParameterIndex], &zero,
                        argument.IncrementingConstant.DestOffsetIn32BitValues, 1);
      break;
    }
    case D3D12_INDIRECT_ARGUMENT_TYPE_CONSTANT_BUFFER_VIEW:
      m_Bindings.erase(argument.ConstantBufferView.RootParameterIndex);
      break;
    case D3D12_INDIRECT_ARGUMENT_TYPE_SHADER_RESOURCE_VIEW:
      m_Bindings.erase(argument.ShaderResourceView.RootParameterIndex);
      break;
    case D3D12_INDIRECT_ARGUMENT_TYPE_UNORDERED_ACCESS_VIEW:
      m_Bindings.erase(argument.UnorderedAccessView.RootParameterIndex);
      break;
    default:
      break;
    }
  }
}

bool PipelineBindingState::GetDescriptorTable(unsigned parameterIndex,
                                              ObjectKey& descriptorHeapKey,
                                              unsigned& descriptorHeapIndex) const {
  auto it = m_Bindings.find(parameterIndex);
  if (it == m_Bindings.end() || it->second.Type != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
    return false;
  }
  descriptorHeapKey = it->second.DescriptorTable.DescriptorHeapKey;
  descriptorHeapIndex = it->second.DescriptorTable.DescriptorHeapIndex;
  return true;
}

void PipelineBindingState::DumpState(std::ofstream& stream,
                                     const PipelineShaderBindings* usedBindings,
                                     const ShaderAccesses* accesses,
                                     const D3D12_COMMAND_SIGNATURE_DESC* commandSignature) {
  const bool tracked = accesses && accesses->IsAvailable();
  // Root parameters set by the arguments of ExecuteIndirect
  std::unordered_set<unsigned> indirectParameters;
  if (commandSignature) {
    for (unsigned i = 0; i < commandSignature->NumArgumentDescs; ++i) {
      unsigned parameterIndex{};
      if (GetRootParameterIndex(commandSignature->pArgumentDescs[i], parameterIndex)) {
        indirectParameters.insert(parameterIndex);
      }
    }
  }
  const std::string unreflectedStages =
      usedBindings ? usedBindings->GetUnreflectedStages() : std::string{};
  stream << "Bindings";
  if (usedBindings) {
    stream << (unreflectedStages.empty()
                   ? " (used by shaders only)"
                   : " (used by shaders only - shader reflection incomplete)");
  }
  stream << "\n";
  if (usedBindings) {
    if (!unreflectedStages.empty()) {
      stream << "\tShader reflection failed for " << unreflectedStages
             << " - all bindings visible to these stages are dumped\n";
    }
    // With the accesses recorded, directly indexed descriptor heaps are dumped below
    if (!tracked) {
      if (usedBindings->UsesDirectHeapIndexing(false)) {
        stream << "\tShaders access ResourceDescriptorHeap directly - used descriptors unknown\n";
      }
      if (usedBindings->UsesDirectHeapIndexing(true)) {
        stream << "\tShaders access SamplerDescriptorHeap directly - used descriptors unknown\n";
      }
    }
  }
  if (accesses) {
    if (!accesses->Error.empty()) {
      stream << "\tShaders not instrumented - " << accesses->Error
             << " - accessed descriptors unknown\n";
    } else if (!tracked) {
      stream << "\tAccesses recorded by instrumented shaders not read back - accessed descriptors "
                "unknown\n";
    } else {
      stream << "\tDescriptors accessed by "
             << accesses->GetStageNames(accesses->GetTrackedStages())
             << " recorded by instrumented shaders"
             << (usedBindings ? " - only accessed descriptors are dumped\n" : "\n");
      if (commandSignature) {
        stream << "\tAccesses are recorded for all the commands of ExecuteIndirect together\n";
      }
      for (unsigned stage = 0; stage < accesses->Stages.size(); ++stage) {
        const ShaderAccesses::Stage& info = accesses->Stages[stage];
        if (info.Present && !info.Instrumented) {
          stream << "\tShader instrumentation failed for " << accesses->GetStageNames(1u << stage)
                 << " - " << info.Error << " - descriptors accessed by this stage unknown\n";
        }
      }
      for (const std::string& note : accesses->Notes) {
        stream << "\t" << note << " - descriptors accessed by its shaders unknown\n";
      }
      if (accesses->HasOutOfRangeRegisterAccess()) {
        stream << "\tShaders accessed descriptors out of the bound ranges\n";
      }
    }
  }
  if (!m_RootSignatureDesc) {
    return;
  }
  for (unsigned parameterIndex = 0; parameterIndex < m_RootSignatureDesc->NumParameters;
       ++parameterIndex) {
    auto it = m_Bindings.find(parameterIndex);
    // Arguments of ExecuteIndirect can't set descriptor tables
    const bool indirect = indirectParameters.contains(parameterIndex) &&
                          m_RootSignatureDesc->pParameters[parameterIndex].ParameterType !=
                              D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
    if (it != m_Bindings.end() || indirect) {
      const D3D12_ROOT_PARAMETER1& rootParameter = m_RootSignatureDesc->pParameters[parameterIndex];

      if (usedBindings && !IsParameterUsed(rootParameter, *usedBindings)) {
        continue;
      }

      // Access of a root descriptor or of root constants
      auto dumpAccess = [&](D3D12_DESCRIPTOR_RANGE_TYPE type, unsigned space,
                            unsigned shaderRegister) {
        if (!tracked) {
          return;
        }
        const D3D12_SHADER_VISIBILITY visibility = rootParameter.ShaderVisibility;
        ShaderAccess access = accesses->GetAccess(visibility, type, space, shaderRegister);
        if (access) {
          stream << " " << accesses->ToString(access);
        } else if (!accesses->GetUntrackedStages(visibility)) {
          stream << " not accessed";
        }
      };

      stream << "\tBinding[" << parameterIndex << "] " << toStr(rootParameter.ParameterType);

      if (indirect) {
        // Set for each command of ExecuteIndirect, the values are dumped with the commands
        stream << " set by ExecuteIndirect arguments";
        if (rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
          // Constants the arguments don't set keep the values set on the command list
          const unsigned num32BitValues = rootParameter.Constants.Num32BitValues;
          const std::vector<bool> indirectConstants =
              GetIndirectConstants(*commandSignature, parameterIndex, num32BitValues);
          if (std::find(indirectConstants.begin(), indirectConstants.end(), false) !=
              indirectConstants.end()) {
            const Binding* binding =
                it != m_Bindings.end() &&
                        it->second.Type == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS
                    ? &it->second
                    : nullptr;
            DumpConstants(stream, num32BitValues, binding, indirectConstants);
          }
          dumpAccess(D3D12_DESCRIPTOR_RANGE_TYPE_CBV, rootParameter.Constants.RegisterSpace,
                     rootParameter.Constants.ShaderRegister);
        } else {
          D3D12_DESCRIPTOR_RANGE_TYPE type = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
          if (rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_SRV) {
            type = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
          } else if (rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_UAV) {
            type = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
          }
          dumpAccess(type, rootParameter.Descriptor.RegisterSpace,
                     rootParameter.Descriptor.ShaderRegister);
        }
        stream << "\n";
        continue;
      }

      Binding& binding = it->second;
      if (rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
        GITS_ASSERT(binding.Type == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE);
        stream << " descriptorHeap O" << binding.DescriptorTable.DescriptorHeapKey << " baseIndex "
               << binding.DescriptorTable.DescriptorHeapIndex << "\n";
        DumpDescriptorTable(stream, rootParameter, binding.DescriptorTable.DescriptorHeapKey,
                            binding.DescriptorTable.DescriptorHeapIndex, usedBindings, "\t\t",
                            accesses);
      } else if (rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_CBV ||
                 rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_SRV ||
                 rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_UAV) {
        GITS_ASSERT(binding.Type == D3D12_ROOT_PARAMETER_TYPE_CBV ||
                    binding.Type == D3D12_ROOT_PARAMETER_TYPE_SRV ||
                    binding.Type == D3D12_ROOT_PARAMETER_TYPE_UAV);
        if (IsAccelerationStructure(rootParameter, usedBindings)) {
          stream << " TLAS";
        }
        stream << " resource O" << binding.Descriptor.ResourceKey << " offset "
               << binding.Descriptor.ResourceOffset;
        D3D12_DESCRIPTOR_RANGE_TYPE type = D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
        if (rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_SRV) {
          type = D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
        } else if (rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_UAV) {
          type = D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
        }
        dumpAccess(type, rootParameter.Descriptor.RegisterSpace,
                   rootParameter.Descriptor.ShaderRegister);
        stream << "\n";
      } else if (rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
        GITS_ASSERT(binding.Type == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS);
        DumpConstants(stream, rootParameter.Constants.Num32BitValues, &binding, {});
        dumpAccess(D3D12_DESCRIPTOR_RANGE_TYPE_CBV, rootParameter.Constants.RegisterSpace,
                   rootParameter.Constants.ShaderRegister);
        stream << "\n";
      } else {
        stream << "\n";
      }
    }
  }
  if (tracked) {
    DumpHeapAccesses(stream, *accesses, false);
    DumpHeapAccesses(stream, *accesses, true);
  }
}

void PipelineBindingState::DumpConstants(std::ofstream& stream,
                                         unsigned num32BitValues,
                                         const Binding* binding,
                                         const std::vector<bool>& indirectConstants) {
  stream << " values [";
  for (unsigned i = 0; i < num32BitValues; ++i) {
    if (i) {
      stream << ", ";
    }
    if (i < indirectConstants.size() && indirectConstants[i]) {
      stream << "indirect";
    } else if (binding && i < binding->ConstantsSet.size() && binding->ConstantsSet[i]) {
      stream << "0x" << std::hex << std::setw(8) << std::setfill('0') << binding->Constants[i]
             << std::dec << std::setfill(' ');
    } else {
      stream << "unset";
    }
  }
  stream << "]";
}

void PipelineBindingState::DumpHeapAccesses(std::ofstream& stream,
                                            const ShaderAccesses& accesses,
                                            bool sampler) {
  const char* name = sampler ? "SamplerDescriptorHeap" : "ResourceDescriptorHeap";
  const unsigned stages = accesses.GetHeapIndexingStages(sampler);
  if (!stages) {
    if (sampler ? accesses.SamplerHeapDirectlyIndexed : accesses.ResourceHeapDirectlyIndexed) {
      stream << "\t" << name << " not indexed directly by shaders\n";
    }
    return;
  }
  const ObjectKey heapKey = sampler ? accesses.SamplerHeapKey : accesses.ResourceHeapKey;
  const std::string stageNames = " (" + accesses.GetStageNames(stages) + ")\n";
  if (!heapKey) {
    stream << "\t" << name << " indexed directly - no descriptor heap set, accessed descriptors "
           << "unknown" << stageNames;
    return;
  }
  stream << "\t" << name << " indexed directly - descriptorHeap O" << heapKey << stageNames;

  const unsigned untrackedStages =
      stages & accesses.GetUntrackedStages(D3D12_SHADER_VISIBILITY_ALL);
  if (untrackedStages) {
    stream << "\t\tDescriptors accessed by " << accesses.GetUntrackedNames(untrackedStages)
           << " unknown\n";
  }
  const unsigned outOfHeapStages = accesses.GetOutOfHeapStages(sampler);
  if (outOfHeapStages) {
    stream << "\t\tDescriptors out of the descriptor heap accessed ("
           << accesses.GetStageNames(outOfHeapStages) << ")\n";
  }
  for (const auto& [index, access] : accesses.GetHeapAccesses(sampler)) {
    std::string annotation = " " + accesses.ToString(access);
    if (!sampler) {
      // Shaders can use a descriptor as a view of another type than it is created with
      DescriptorHeapTracker::Descriptor* descriptor =
          m_DescriptorService.GetDescriptor(heapKey, index);
      const char* created{};
      unsigned createdAs{};
      if (descriptor) {
        switch (descriptor->Type) {
        case DescriptorHeapTracker::Descriptor::DescriptorType::SRV:
          created = "SRV";
          createdAs = 1u << D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
          break;
        case DescriptorHeapTracker::Descriptor::DescriptorType::UAV:
          created = "UAV";
          createdAs = 1u << D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
          break;
        case DescriptorHeapTracker::Descriptor::DescriptorType::CBV:
          created = "CBV";
          createdAs = 1u << D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
          break;
        default:
          break;
        }
      }
      if (created && (access.UsedAs & ~createdAs)) {
        annotation += std::string(" - created as ") + created;
      }
    }
    DumpDescriptor(stream, heapKey, index, sampler, "\t\t", annotation);
  }
}

bool PipelineBindingState::IsParameterUsed(const D3D12_ROOT_PARAMETER1& rootParameter,
                                           const PipelineShaderBindings& usedBindings) {
  const D3D12_SHADER_VISIBILITY visibility = rootParameter.ShaderVisibility;
  switch (rootParameter.ParameterType) {
  case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE:
    for (unsigned r = 0; r < rootParameter.DescriptorTable.NumDescriptorRanges; ++r) {
      const D3D12_DESCRIPTOR_RANGE1& range = rootParameter.DescriptorTable.pDescriptorRanges[r];
      if (usedBindings.IsRangeUsed(visibility, range.RangeType, range.RegisterSpace,
                                   range.BaseShaderRegister, range.NumDescriptors, true)) {
        return true;
      }
    }
    return false;
  case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
    return usedBindings.IsUsed(visibility, D3D12_DESCRIPTOR_RANGE_TYPE_CBV,
                               rootParameter.Constants.RegisterSpace,
                               rootParameter.Constants.ShaderRegister, false);
  case D3D12_ROOT_PARAMETER_TYPE_CBV:
    return usedBindings.IsUsed(visibility, D3D12_DESCRIPTOR_RANGE_TYPE_CBV,
                               rootParameter.Descriptor.RegisterSpace,
                               rootParameter.Descriptor.ShaderRegister, false);
  case D3D12_ROOT_PARAMETER_TYPE_SRV:
    return usedBindings.IsUsed(visibility, D3D12_DESCRIPTOR_RANGE_TYPE_SRV,
                               rootParameter.Descriptor.RegisterSpace,
                               rootParameter.Descriptor.ShaderRegister, false);
  case D3D12_ROOT_PARAMETER_TYPE_UAV:
    return usedBindings.IsUsed(visibility, D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
                               rootParameter.Descriptor.RegisterSpace,
                               rootParameter.Descriptor.ShaderRegister, false);
  default:
    return true;
  }
}

bool PipelineBindingState::IsAccelerationStructure(const D3D12_ROOT_PARAMETER1& rootParameter,
                                                   const PipelineShaderBindings* usedBindings) {
  return usedBindings && rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_SRV &&
         usedBindings->IsAccelerationStructure(rootParameter.ShaderVisibility,
                                               rootParameter.Descriptor.RegisterSpace,
                                               rootParameter.Descriptor.ShaderRegister);
}

void PipelineBindingState::DumpDescriptorTable(std::ofstream& stream,
                                               const D3D12_ROOT_PARAMETER1& rootParameter,
                                               ObjectKey descriptorHeapKey,
                                               unsigned descriptorHeapIndex,
                                               const PipelineShaderBindings* usedBindings,
                                               const std::string& indent,
                                               const ShaderAccesses* accesses,
                                               bool anyShaderRecord) {
  const D3D12_SHADER_VISIBILITY visibility = rootParameter.ShaderVisibility;
  const std::string descriptorIndent = indent + "\t";
  const bool tracked = accesses && accesses->IsAvailable();
  // Stages which can use the descriptors without their accesses being recorded
  const unsigned untrackedStages = tracked ? accesses->GetUntrackedStages(visibility) : 0;

  unsigned index = descriptorHeapIndex;
  for (unsigned rangeIndex = 0; rangeIndex < rootParameter.DescriptorTable.NumDescriptorRanges;
       ++rangeIndex) {
    const D3D12_DESCRIPTOR_RANGE1& range =
        rootParameter.DescriptorTable.pDescriptorRanges[rangeIndex];
    const bool sampler = range.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
    if (range.OffsetInDescriptorsFromTableStart != D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND) {
      index = range.OffsetInDescriptorsFromTableStart + descriptorHeapIndex;
    }
    const unsigned rangeStart = index;
    if (range.NumDescriptors != UINT_MAX) {
      index += range.NumDescriptors;
    }
    if (usedBindings &&
        !usedBindings->IsRangeUsed(visibility, range.RangeType, range.RegisterSpace,
                                   range.BaseShaderRegister, range.NumDescriptors, true)) {
      continue;
    }
    stream << indent << "Range[" << rangeIndex << "] " << toStr(range.RangeType);
    if (range.NumDescriptors == UINT_MAX) {
      stream << " UNBOUNDED\n";
      if (!tracked) {
        continue;
      }
      if (untrackedStages) {
        stream << descriptorIndent << "Descriptors accessed by "
               << accesses->GetUntrackedNames(untrackedStages) << " unknown\n";
      }
      for (const auto& [shaderRegister, access] : accesses->GetAccesses(
               visibility, range.RangeType, range.RegisterSpace, range.BaseShaderRegister)) {
        DumpDescriptor(stream, descriptorHeapKey,
                       rangeStart + (shaderRegister - range.BaseShaderRegister), sampler,
                       descriptorIndent, " " + accesses->ToString(access, anyShaderRecord));
      }
      continue;
    }
    stream << " num " << range.NumDescriptors << "\n";
    for (unsigned i = 0; i < range.NumDescriptors; ++i) {
      const unsigned shaderRegister = range.BaseShaderRegister + i;
      std::string annotation;
      if (tracked) {
        ShaderAccess access =
            accesses->GetAccess(visibility, range.RangeType, range.RegisterSpace, shaderRegister);
        if (access) {
          annotation = " " + accesses->ToString(access, anyShaderRecord);
        } else if (usedBindings &&
                   (!untrackedStages ||
                    !usedBindings->IsUsed(visibility, range.RangeType, range.RegisterSpace,
                                          shaderRegister, true, untrackedStages))) {
          // Neither accessed nor referenced by a shader whose accesses are not recorded
          continue;
        }
      } else if (usedBindings && !usedBindings->IsUsed(visibility, range.RangeType,
                                                       range.RegisterSpace, shaderRegister, true)) {
        continue;
      }
      DumpDescriptor(stream, descriptorHeapKey, rangeStart + i, sampler, descriptorIndent,
                     annotation);
    }
  }
}

void PipelineBindingState::DumpDescriptor(std::ofstream& stream,
                                          ObjectKey descriptorHeapKey,
                                          unsigned descriptorHeapIndex,
                                          bool sampler,
                                          const std::string& indent,
                                          const std::string& annotation) {
  const std::string viewIndent = indent + "\t";
  DescriptorHeapTracker::Descriptor* descriptor =
      m_DescriptorService.GetDescriptor(descriptorHeapKey, descriptorHeapIndex);
  if (sampler) {
    stream << indent << "Sampler " << descriptorHeapIndex << annotation << "\n";
    if (descriptor && descriptor->IsDesc) {
      stream << viewIndent;
      DumpSampler(stream, descriptor->SamplerDesc);
      stream << "\n";
    }
    return;
  }
  // Acceleration structure views are created without a resource
  const bool accelerationStructure =
      descriptor && descriptor->IsDesc &&
      descriptor->Type == DescriptorHeapTracker::Descriptor::DescriptorType::SRV &&
      descriptor->ShaderResourceViewDesc.ViewDimension ==
          D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
  const ObjectKey resourceKey =
      !descriptor
          ? ObjectKey{}
          : (accelerationStructure ? descriptor->RaytracingLocationKey : descriptor->ResourceKey);
  if (!resourceKey) {
    // Descriptors without a resource are dumped only if shaders accessed them
    if (!annotation.empty()) {
      stream << indent << "Descriptor " << descriptorHeapIndex << " without resource" << annotation
             << "\n";
    }
    return;
  }
  if (accelerationStructure) {
    stream << indent << "Descriptor " << descriptorHeapIndex << " TLAS resource O" << resourceKey
           << " offset " << descriptor->RaytracingLocationOffset << annotation << "\n";
  } else {
    stream << indent << "Descriptor " << descriptorHeapIndex << " resource O" << resourceKey
           << annotation << "\n";
    if (!descriptor->IsDesc) {
      return;
    }
  }
  if (descriptor->Type == DescriptorHeapTracker::Descriptor::DescriptorType::SRV) {
    stream << viewIndent;
    DumpShaderResourceView(stream, descriptor->ShaderResourceViewDesc);
    stream << "\n";
  } else if (descriptor->Type == DescriptorHeapTracker::Descriptor::DescriptorType::UAV) {
    if (descriptor->UavCounterResourceKey) {
      stream << viewIndent << "UavCounter resource O" << descriptor->UavCounterResourceKey << "\n";
    }
    stream << viewIndent;
    DumpUnorderedAccessView(stream, descriptor->UnorderedAccessViewDesc);
    stream << "\n";
  } else if (descriptor->Type == DescriptorHeapTracker::Descriptor::DescriptorType::CBV) {
    stream << viewIndent << "C_B_V\n";
  }
}

std::vector<UavView> PipelineBindingState::GetUAVs(const PipelineShaderBindings* usedBindings) {
  std::vector<UavView> uavs;
  if (!m_RootSignatureDesc) {
    return uavs;
  }
  auto addUavView = [&uavs](const UavView& view) {
    if (view.ResourceKey && std::find(uavs.begin(), uavs.end(), view) == uavs.end()) {
      uavs.push_back(view);
    }
  };
  auto addUav = [&addUavView](ObjectKey key) {
    UavView view{};
    view.ResourceKey = key;
    addUavView(view);
  };
  auto addUavDesc = [&addUavView](ObjectKey key, const D3D12_UNORDERED_ACCESS_VIEW_DESC& desc) {
    UavView view{};
    view.ResourceKey = key;
    view.HasDesc = true;
    switch (desc.ViewDimension) {
    case D3D12_UAV_DIMENSION_TEXTURE1D:
      view.MipSlice = desc.Texture1D.MipSlice;
      view.ArraySize = 1;
      break;
    case D3D12_UAV_DIMENSION_TEXTURE1DARRAY:
      view.MipSlice = desc.Texture1DArray.MipSlice;
      view.FirstArraySlice = desc.Texture1DArray.FirstArraySlice;
      view.ArraySize = desc.Texture1DArray.ArraySize;
      break;
    case D3D12_UAV_DIMENSION_TEXTURE2D:
      view.MipSlice = desc.Texture2D.MipSlice;
      view.PlaneSlice = desc.Texture2D.PlaneSlice;
      view.ArraySize = 1;
      break;
    case D3D12_UAV_DIMENSION_TEXTURE2DARRAY:
      view.MipSlice = desc.Texture2DArray.MipSlice;
      view.FirstArraySlice = desc.Texture2DArray.FirstArraySlice;
      view.ArraySize = desc.Texture2DArray.ArraySize;
      view.PlaneSlice = desc.Texture2DArray.PlaneSlice;
      break;
    case D3D12_UAV_DIMENSION_TEXTURE2DMS:
      view.ArraySize = 1;
      break;
    case D3D12_UAV_DIMENSION_TEXTURE2DMSARRAY:
      view.FirstArraySlice = desc.Texture2DMSArray.FirstArraySlice;
      view.ArraySize = desc.Texture2DMSArray.ArraySize;
      break;
    case D3D12_UAV_DIMENSION_TEXTURE3D:
      view.MipSlice = desc.Texture3D.MipSlice;
      break;
    default:
      view.HasDesc = false;
      break;
    }
    addUavView(view);
  };
  for (unsigned parameterIndex = 0; parameterIndex < m_RootSignatureDesc->NumParameters;
       ++parameterIndex) {
    auto it = m_Bindings.find(parameterIndex);
    if (it == m_Bindings.end()) {
      continue;
    }
    const D3D12_ROOT_PARAMETER1& rootParameter = m_RootSignatureDesc->pParameters[parameterIndex];
    const D3D12_SHADER_VISIBILITY visibility = rootParameter.ShaderVisibility;
    Binding& binding = it->second;

    if (rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_UAV) {
      if (binding.Type != D3D12_ROOT_PARAMETER_TYPE_UAV) {
        continue;
      }
      if (usedBindings && !usedBindings->IsUsed(visibility, D3D12_DESCRIPTOR_RANGE_TYPE_UAV,
                                                rootParameter.Descriptor.RegisterSpace,
                                                rootParameter.Descriptor.ShaderRegister, false)) {
        continue;
      }
      addUav(binding.Descriptor.ResourceKey);
    } else if (rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
      if (binding.Type != D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
        continue;
      }
      unsigned index = binding.DescriptorTable.DescriptorHeapIndex;
      for (unsigned rangeIndex = 0; rangeIndex < rootParameter.DescriptorTable.NumDescriptorRanges;
           ++rangeIndex) {
        const D3D12_DESCRIPTOR_RANGE1& range =
            rootParameter.DescriptorTable.pDescriptorRanges[rangeIndex];
        if (range.NumDescriptors == UINT_MAX) {
          continue;
        }
        if (range.OffsetInDescriptorsFromTableStart != D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND) {
          index =
              range.OffsetInDescriptorsFromTableStart + binding.DescriptorTable.DescriptorHeapIndex;
        }
        if (range.RangeType != D3D12_DESCRIPTOR_RANGE_TYPE_UAV) {
          index += range.NumDescriptors;
          continue;
        }
        for (unsigned i = 0; i < range.NumDescriptors; ++i, ++index) {
          if (usedBindings &&
              !usedBindings->IsUsed(visibility, range.RangeType, range.RegisterSpace,
                                    range.BaseShaderRegister + i, true)) {
            continue;
          }
          DescriptorHeapTracker::Descriptor* descriptor =
              m_DescriptorService.GetDescriptor(binding.DescriptorTable.DescriptorHeapKey, index);
          if (descriptor && descriptor->ResourceKey &&
              descriptor->Type == DescriptorHeapTracker::Descriptor::DescriptorType::UAV) {
            if (descriptor->IsDesc) {
              addUavDesc(descriptor->ResourceKey, descriptor->UnorderedAccessViewDesc);
            } else {
              addUav(descriptor->ResourceKey);
            }
          }
        }
      }
    }
  }
  return uavs;
}

void PipelineBindingState::DumpShaderResourceView(std::ofstream& stream,
                                                  const D3D12_SHADER_RESOURCE_VIEW_DESC& desc) {
  stream << toStr(desc.Format) << ", " << toStr(desc.ViewDimension) << std::hex << ", 0x"
         << desc.Shader4ComponentMapping << std::dec << ", {";
  switch (desc.ViewDimension) {
  case D3D12_SRV_DIMENSION_BUFFER:
    stream << desc.Buffer.FirstElement << ", " << desc.Buffer.NumElements << ", "
           << desc.Buffer.StructureByteStride << ", " << toStr(desc.Buffer.Flags);
    break;
  case D3D12_SRV_DIMENSION_TEXTURE1D:
    stream << desc.Texture1D.MostDetailedMip << ", " << desc.Texture1D.MipLevels << ", "
           << desc.Texture1D.ResourceMinLODClamp;
    break;
  case D3D12_SRV_DIMENSION_TEXTURE1DARRAY:
    stream << desc.Texture1DArray.MostDetailedMip << ", " << desc.Texture1DArray.MipLevels << ", "
           << desc.Texture1DArray.FirstArraySlice << ", " << desc.Texture1DArray.ArraySize << ", "
           << desc.Texture1DArray.ResourceMinLODClamp;
    break;
  case D3D12_SRV_DIMENSION_TEXTURE2D:
    stream << desc.Texture2D.MostDetailedMip << ", " << desc.Texture2D.MipLevels << ", "
           << desc.Texture2D.PlaneSlice << ", " << desc.Texture2D.ResourceMinLODClamp;
    break;
  case D3D12_SRV_DIMENSION_TEXTURE2DARRAY:
    stream << desc.Texture2DArray.MostDetailedMip << ", " << desc.Texture2DArray.MipLevels << ", "
           << desc.Texture2DArray.FirstArraySlice << ", " << desc.Texture2DArray.ArraySize << ", "
           << desc.Texture2DArray.PlaneSlice << ", " << desc.Texture2DArray.ResourceMinLODClamp;
    break;
  case D3D12_SRV_DIMENSION_TEXTURE2DMS:
    break;
  case D3D12_SRV_DIMENSION_TEXTURE2DMSARRAY:
    stream << desc.Texture2DMSArray.FirstArraySlice << ", " << desc.Texture2DMSArray.ArraySize;
    break;
  case D3D12_SRV_DIMENSION_TEXTURE3D:
    stream << desc.Texture3D.MostDetailedMip << ", " << desc.Texture3D.MipLevels << ", "
           << desc.Texture3D.ResourceMinLODClamp;
    break;
  case D3D12_SRV_DIMENSION_TEXTURECUBE:
    stream << desc.TextureCube.MostDetailedMip << ", " << desc.TextureCube.MipLevels << ", "
           << desc.TextureCube.ResourceMinLODClamp;
    break;
  case D3D12_SRV_DIMENSION_TEXTURECUBEARRAY:
    stream << desc.TextureCubeArray.MostDetailedMip << ", " << desc.TextureCubeArray.MipLevels
           << ", " << desc.TextureCubeArray.First2DArrayFace << ", "
           << desc.TextureCubeArray.NumCubes << ", " << desc.TextureCubeArray.ResourceMinLODClamp;
    break;
  case D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE:
    break;
  }
  stream << "}";
}

void PipelineBindingState::DumpUnorderedAccessView(std::ofstream& stream,
                                                   const D3D12_UNORDERED_ACCESS_VIEW_DESC& desc) {
  stream << toStr(desc.Format) << ", " << toStr(desc.ViewDimension) << ", {";
  switch (desc.ViewDimension) {
  case D3D12_UAV_DIMENSION_BUFFER:
    stream << desc.Buffer.FirstElement << ", " << desc.Buffer.NumElements << ", "
           << desc.Buffer.StructureByteStride << ", " << desc.Buffer.CounterOffsetInBytes << ", "
           << toStr(desc.Buffer.Flags);
    break;
  case D3D12_UAV_DIMENSION_TEXTURE1D:
    stream << desc.Texture1D.MipSlice;
    break;
  case D3D12_UAV_DIMENSION_TEXTURE1DARRAY:
    stream << desc.Texture1DArray.MipSlice << ", " << desc.Texture1DArray.FirstArraySlice << ", "
           << desc.Texture1DArray.ArraySize;
    break;
  case D3D12_UAV_DIMENSION_TEXTURE2D:
    stream << desc.Texture2D.MipSlice << ", " << desc.Texture2D.PlaneSlice;
    break;
  case D3D12_UAV_DIMENSION_TEXTURE2DARRAY:
    stream << desc.Texture2DArray.MipSlice << ", " << desc.Texture2DArray.FirstArraySlice << ", "
           << desc.Texture2DArray.ArraySize << ", " << desc.Texture2DArray.PlaneSlice;
    break;
  case D3D12_UAV_DIMENSION_TEXTURE2DMS:
    break;
  case D3D12_UAV_DIMENSION_TEXTURE2DMSARRAY:
    stream << desc.Texture2DMSArray.FirstArraySlice << ", " << desc.Texture2DMSArray.ArraySize;
    break;
  case D3D12_UAV_DIMENSION_TEXTURE3D:
    stream << desc.Texture3D.MipSlice << ", " << desc.Texture3D.FirstWSlice << ", "
           << desc.Texture3D.WSize;
    break;
  }
  stream << "}";
}

void PipelineBindingState::DumpSampler(std::ofstream& stream, const D3D12_SAMPLER_DESC& desc) {
  stream << toStr(desc.Filter) << ", " << toStr(desc.AddressU) << ", " << toStr(desc.AddressV)
         << ", " << toStr(desc.AddressW) << ", " << desc.MipLODBias << ", " << desc.MaxAnisotropy
         << ", " << toStr(desc.ComparisonFunc) << ", {" << desc.BorderColor[0] << ", "
         << desc.BorderColor[1] << ", " << desc.BorderColor[2] << ", " << desc.BorderColor[3]
         << "}, " << desc.MinLOD << ", " << desc.MaxLOD;
}

} // namespace DirectX
} // namespace gits
