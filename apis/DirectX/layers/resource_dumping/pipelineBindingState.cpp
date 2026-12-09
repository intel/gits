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

namespace gits {
namespace DirectX {

void PipelineBindingState::Reset() {
  m_RootSignatureDesc = nullptr;
  m_Bindings.clear();
}

void PipelineBindingState::SetRootSignature(D3D12_ROOT_SIGNATURE_DESC2* desc) {
  m_RootSignatureDesc = desc;
}

void PipelineBindingState::SetDescriptorTable(unsigned parameterIndex,
                                              ObjectKey descriptorHeapKey,
                                              unsigned descriptorHeapIndex) {
  Binding& binding = m_Bindings[parameterIndex];
  binding.Type = D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE;
  binding.DescriptorTable.DescriptorHeapKey = descriptorHeapKey;
  binding.DescriptorTable.DescriptorHeapIndex = descriptorHeapIndex;
}

void PipelineBindingState::SetConstant(unsigned parameterIndex, unsigned data, unsigned offset) {
  Binding& binding = m_Bindings[parameterIndex];
  binding.Type = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
}

void PipelineBindingState::SetConstants(unsigned parameterIndex,
                                        unsigned* data,
                                        unsigned offset,
                                        unsigned size) {
  Binding& binding = m_Bindings[parameterIndex];
  binding.Type = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
}

void PipelineBindingState::SetConstantBufferView(unsigned parameterIndex,
                                                 ObjectKey resourceKey,
                                                 unsigned resourceOffset) {
  Binding& binding = m_Bindings[parameterIndex];
  binding.Type = D3D12_ROOT_PARAMETER_TYPE_CBV;
  binding.Descriptor.ResourceKey = resourceKey;
  binding.Descriptor.ResourceOffset = resourceOffset;
}

void PipelineBindingState::SetUnorderedAccessView(unsigned parameterIndex,
                                                  ObjectKey resourceKey,
                                                  unsigned resourceOffset) {
  Binding& binding = m_Bindings[parameterIndex];
  binding.Type = D3D12_ROOT_PARAMETER_TYPE_UAV;
  binding.Descriptor.ResourceKey = resourceKey;
  binding.Descriptor.ResourceOffset = resourceOffset;
}

void PipelineBindingState::SetShaderResourceView(unsigned parameterIndex,
                                                 ObjectKey resourceKey,
                                                 unsigned resourceOffset) {
  Binding& binding = m_Bindings[parameterIndex];
  binding.Type = D3D12_ROOT_PARAMETER_TYPE_SRV;
  binding.Descriptor.ResourceKey = resourceKey;
  binding.Descriptor.ResourceOffset = resourceOffset;
}

void PipelineBindingState::DumpState(std::ofstream& stream,
                                     const PipelineShaderBindings* usedBindings) {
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
    if (usedBindings->UsesDirectHeapIndexing(false)) {
      stream << "\tShaders access ResourceDescriptorHeap directly - used descriptors unknown\n";
    }
    if (usedBindings->UsesDirectHeapIndexing(true)) {
      stream << "\tShaders access SamplerDescriptorHeap directly - used descriptors unknown\n";
    }
  }
  if (!m_RootSignatureDesc) {
    return;
  }
  for (unsigned parameterIndex = 0; parameterIndex < m_RootSignatureDesc->NumParameters;
       ++parameterIndex) {
    auto it = m_Bindings.find(parameterIndex);
    if (it != m_Bindings.end()) {
      const D3D12_ROOT_PARAMETER1& rootParameter = m_RootSignatureDesc->pParameters[parameterIndex];

      if (usedBindings && !IsParameterUsed(rootParameter, *usedBindings)) {
        continue;
      }

      stream << "\tBinding[" << parameterIndex << "] " << toStr(rootParameter.ParameterType);

      Binding& binding = it->second;
      if (rootParameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
        GITS_ASSERT(binding.Type == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE);
        stream << " descriptorHeap O" << binding.DescriptorTable.DescriptorHeapKey << " baseIndex "
               << binding.DescriptorTable.DescriptorHeapIndex << "\n";
        DumpDescriptorTable(stream, rootParameter, binding.DescriptorTable.DescriptorHeapKey,
                            binding.DescriptorTable.DescriptorHeapIndex, usedBindings, "\t\t");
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
               << binding.Descriptor.ResourceOffset << "\n";
      } else if (D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
        GITS_ASSERT(binding.Type == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS);
        stream << "\n";
      } else {
        stream << "\n";
      }
    }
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
                                               const std::string& indent) {
  const D3D12_SHADER_VISIBILITY visibility = rootParameter.ShaderVisibility;
  const std::string descriptorIndent = indent + "\t";
  const std::string viewIndent = descriptorIndent + "\t";

  unsigned index = descriptorHeapIndex;
  for (unsigned rangeIndex = 0; rangeIndex < rootParameter.DescriptorTable.NumDescriptorRanges;
       ++rangeIndex) {
    const D3D12_DESCRIPTOR_RANGE1& range =
        rootParameter.DescriptorTable.pDescriptorRanges[rangeIndex];
    if (usedBindings &&
        !usedBindings->IsRangeUsed(visibility, range.RangeType, range.RegisterSpace,
                                   range.BaseShaderRegister, range.NumDescriptors, true)) {
      if (range.NumDescriptors != UINT_MAX) {
        if (range.OffsetInDescriptorsFromTableStart != D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND) {
          index = range.OffsetInDescriptorsFromTableStart + descriptorHeapIndex;
        }
        index += range.NumDescriptors;
      }
      continue;
    }
    stream << indent << "Range[" << rangeIndex << "] " << toStr(range.RangeType);
    if (range.NumDescriptors == UINT_MAX) {
      stream << " UNBOUNDED\n";
      continue;
    }
    stream << " num " << range.NumDescriptors << "\n";
    if (range.OffsetInDescriptorsFromTableStart != D3D12_DESCRIPTOR_RANGE_OFFSET_APPEND) {
      index = range.OffsetInDescriptorsFromTableStart + descriptorHeapIndex;
    }
    for (unsigned i = 0; i < range.NumDescriptors; ++i, ++index) {
      if (usedBindings && !usedBindings->IsUsed(visibility, range.RangeType, range.RegisterSpace,
                                                range.BaseShaderRegister + i, true)) {
        continue;
      }
      DescriptorHeapTracker::Descriptor* descriptor =
          m_DescriptorService.GetDescriptor(descriptorHeapKey, index);
      if (range.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER) {
        stream << descriptorIndent << "Sampler " << index << "\n";
        if (descriptor && descriptor->IsDesc) {
          stream << viewIndent;
          DumpSampler(stream, descriptor->SamplerDesc);
          stream << "\n";
        }
        continue;
      }
      if (!descriptor) {
        continue;
      }
      // Acceleration structure views are created without a resource
      const bool accelerationStructure =
          descriptor->IsDesc &&
          descriptor->Type == DescriptorHeapTracker::Descriptor::DescriptorType::SRV &&
          descriptor->ShaderResourceViewDesc.ViewDimension ==
              D3D12_SRV_DIMENSION_RAYTRACING_ACCELERATION_STRUCTURE;
      if (accelerationStructure) {
        if (!descriptor->RaytracingLocationKey) {
          continue;
        }
        stream << descriptorIndent << "Descriptor " << index << " TLAS resource O"
               << descriptor->RaytracingLocationKey << " offset "
               << descriptor->RaytracingLocationOffset << "\n";
      } else {
        if (!descriptor->ResourceKey) {
          continue;
        }
        stream << descriptorIndent << "Descriptor " << index << " resource O"
               << descriptor->ResourceKey << "\n";
        if (!descriptor->IsDesc) {
          continue;
        }
      }
      if (descriptor->Type == DescriptorHeapTracker::Descriptor::DescriptorType::SRV) {
        stream << viewIndent;
        DumpShaderResourceView(stream, descriptor->ShaderResourceViewDesc);
        stream << "\n";
      } else if (descriptor->Type == DescriptorHeapTracker::Descriptor::DescriptorType::UAV) {
        if (descriptor->UavCounterResourceKey) {
          stream << viewIndent << "UavCounter resource O" << descriptor->UavCounterResourceKey
                 << "\n";
        }
        stream << viewIndent;
        DumpUnorderedAccessView(stream, descriptor->UnorderedAccessViewDesc);
        stream << "\n";
      } else if (descriptor->Type == DescriptorHeapTracker::Descriptor::DescriptorType::CBV) {
        stream << viewIndent << "C_B_V\n";
      }
    }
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
    stream << desc.RaytracingAccelerationStructure.Location;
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
