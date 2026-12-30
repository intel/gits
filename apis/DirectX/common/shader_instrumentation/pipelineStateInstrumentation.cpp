// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "pipelineStateInstrumentation.h"
#include "rootArguments.h"
#include "shaderReflection.h"
#include "resourceStateEnhanced.h"
#include "log.h"

#include <d3dx12/d3dx12_pipeline_state_stream.h>

#include <algorithm>
#include <cstring>
#include <map>
#include <sstream>
#include <vector>

namespace gits {
namespace DirectX {

namespace {

// The buffer of instrumented shaders grows with the descriptor heaps bound to unbounded ranges
// or indexed directly.
constexpr UINT64 MaxBufferSize = 512ull * 1024 * 1024;
// A buffer is cleared by copying this many zeroes at a time
constexpr UINT64 ZeroBufferSize = 8ull * 1024 * 1024;
// Size of a root signature in DWORDs
constexpr unsigned MaxRootSignatureCost = 64;
constexpr unsigned RootDescriptorCost = 2;

// Counts the packed accesses of a command in the pending size for as long as they are kept
class BufferReservation {
public:
  BufferReservation(std::shared_ptr<std::atomic<UINT64>> pendingSize, UINT64 size)
      : m_PendingSize(std::move(pendingSize)), m_Size(size) {
    *m_PendingSize += m_Size;
  }
  ~BufferReservation() {
    *m_PendingSize -= m_Size;
  }
  BufferReservation(const BufferReservation&) = delete;
  BufferReservation& operator=(const BufferReservation&) = delete;

private:
  std::shared_ptr<std::atomic<UINT64>> m_PendingSize;
  UINT64 m_Size{};
};

size_t GetSubobjectSize(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type) {
  switch (type) {
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_ROOT_SIGNATURE);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS:
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_VS);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_STREAM_OUTPUT:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_STREAM_OUTPUT);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_BLEND:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_BLEND_DESC);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_MASK:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_SAMPLE_MASK);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_NODE_MASK:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_NODE_MASK);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_RASTERIZER);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER1:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_RASTERIZER1);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RASTERIZER2:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_RASTERIZER2);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL1:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL1);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL2:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL2);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_INPUT_LAYOUT:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_INPUT_LAYOUT);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_IB_STRIP_CUT_VALUE:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_IB_STRIP_CUT_VALUE);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PRIMITIVE_TOPOLOGY:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_PRIMITIVE_TOPOLOGY);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_RENDER_TARGET_FORMATS:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_RENDER_TARGET_FORMATS);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DEPTH_STENCIL_FORMAT:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_DEPTH_STENCIL_FORMAT);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_SAMPLE_DESC:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_SAMPLE_DESC);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_CACHED_PSO);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_FLAGS:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_FLAGS);
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VIEW_INSTANCING:
    return sizeof(CD3DX12_PIPELINE_STATE_STREAM_VIEW_INSTANCING);
  default:
    return 0;
  }
}

// Returns false for a subobject that is not a shader
bool GetShaderStage(D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, unsigned& stage) {
  switch (type) {
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_VS:
    stage = D3D12_SHADER_VISIBILITY_VERTEX;
    return true;
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_HS:
    stage = D3D12_SHADER_VISIBILITY_HULL;
    return true;
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_DS:
    stage = D3D12_SHADER_VISIBILITY_DOMAIN;
    return true;
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_GS:
    stage = D3D12_SHADER_VISIBILITY_GEOMETRY;
    return true;
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_PS:
    stage = D3D12_SHADER_VISIBILITY_PIXEL;
    return true;
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_AS:
    stage = D3D12_SHADER_VISIBILITY_AMPLIFICATION;
    return true;
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_MS:
    stage = D3D12_SHADER_VISIBILITY_MESH;
    return true;
  case D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CS:
    stage = D3D12_SHADER_VISIBILITY_ALL;
    return true;
  default:
    return false;
  }
}

// Returns false if the stream has a subobject of an unknown size
template <typename Visitor>
bool VisitPipelineStream(void* stream, size_t size, Visitor&& visitor) {
  size_t offset = 0;
  while (offset < size) {
    void* data = static_cast<char*>(stream) + offset;
    const D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type =
        *static_cast<D3D12_PIPELINE_STATE_SUBOBJECT_TYPE*>(data);
    const size_t subobjectSize = GetSubobjectSize(type);
    if (!subobjectSize || offset + subobjectSize > size) {
      return false;
    }
    visitor(type, data);
    offset += subobjectSize;
  }
  return true;
}

std::string HrToString(HRESULT hr) {
  std::ostringstream stream;
  stream << "0x" << std::hex << static_cast<unsigned>(hr);
  return stream.str();
}

std::string BlobToString(ID3DBlob* blob) {
  if (!blob || !blob->GetBufferSize()) {
    return {};
  }
  std::string text(static_cast<const char*>(blob->GetBufferPointer()), blob->GetBufferSize());
  while (!text.empty() && (text.back() == '\0' || text.back() == '\n' || text.back() == '\r')) {
    text.pop_back();
  }
  std::replace(text.begin(), text.end(), '\n', ' ');
  return text;
}

using RegisterKey = std::pair<D3D12_DESCRIPTOR_RANGE_TYPE, unsigned>;

// Adds the numbers of registers a root signature binds, counted from the register 0, by type
// and space.
// visible - tells if root parameters of a visibility apply
// unboundedCount - returns the number of descriptors of an unbounded range
template <typename Visible, typename UnboundedCount>
void AddBoundRegisters(const D3D12_ROOT_SIGNATURE_DESC2& rootSignature,
                       Visible&& visible,
                       UnboundedCount&& unboundedCount,
                       std::map<RegisterKey, UINT64>& registers) {
  auto add = [&registers](D3D12_DESCRIPTOR_RANGE_TYPE type, unsigned space, UINT64 end) {
    UINT64& count = registers[{type, space}];
    count = std::max(count, end);
  };
  for (unsigned i = 0; i < rootSignature.NumParameters; ++i) {
    const D3D12_ROOT_PARAMETER1& parameter = rootSignature.pParameters[i];
    if (!visible(parameter.ShaderVisibility)) {
      continue;
    }
    switch (parameter.ParameterType) {
    case D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE:
      for (unsigned r = 0; r < parameter.DescriptorTable.NumDescriptorRanges; ++r) {
        const D3D12_DESCRIPTOR_RANGE1& range = parameter.DescriptorTable.pDescriptorRanges[r];
        const UINT64 count =
            range.NumDescriptors == UINT_MAX ? unboundedCount(i, r, range) : range.NumDescriptors;
        add(range.RangeType, range.RegisterSpace, range.BaseShaderRegister + count);
      }
      break;
    case D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS:
      add(D3D12_DESCRIPTOR_RANGE_TYPE_CBV, parameter.Constants.RegisterSpace,
          static_cast<UINT64>(parameter.Constants.ShaderRegister) + 1);
      break;
    case D3D12_ROOT_PARAMETER_TYPE_CBV:
      add(D3D12_DESCRIPTOR_RANGE_TYPE_CBV, parameter.Descriptor.RegisterSpace,
          static_cast<UINT64>(parameter.Descriptor.ShaderRegister) + 1);
      break;
    case D3D12_ROOT_PARAMETER_TYPE_SRV:
      add(D3D12_DESCRIPTOR_RANGE_TYPE_SRV, parameter.Descriptor.RegisterSpace,
          static_cast<UINT64>(parameter.Descriptor.ShaderRegister) + 1);
      break;
    case D3D12_ROOT_PARAMETER_TYPE_UAV:
      add(D3D12_DESCRIPTOR_RANGE_TYPE_UAV, parameter.Descriptor.RegisterSpace,
          static_cast<UINT64>(parameter.Descriptor.ShaderRegister) + 1);
      break;
    default:
      break;
    }
  }
  // Registers of static samplers are recorded too, not to be taken for out of range ones
  for (unsigned i = 0; i < rootSignature.NumStaticSamplers; ++i) {
    const D3D12_STATIC_SAMPLER_DESC1& sampler = rootSignature.pStaticSamplers[i];
    if (visible(sampler.ShaderVisibility)) {
      add(D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER, sampler.RegisterSpace,
          static_cast<UINT64>(sampler.ShaderRegister) + 1);
    }
  }
}

// Assigns locations in the buffer to the registers of a type and space. A slot is left unused
// after them, as the instrumentation pass records an access of the register right after the
// range into it.
// Returns false if the buffer would exceed its limit
bool AddRegisterRange(const RegisterKey& key,
                      UINT64 count,
                      UINT64& slots,
                      ShaderAccesses::Stage& stage) {
  if (slots + count + 1 > MaxBufferSize / ShaderAccessSlotSize) {
    return false;
  }
  ShaderAccesses::RegisterRange range{};
  range.Type = key.first;
  range.Space = key.second;
  range.NumRegisters = static_cast<unsigned>(count);
  range.StartSlot = static_cast<unsigned>(slots);
  stage.Ranges.push_back(range);
  slots += count + 1;
  return true;
}

} // namespace

PipelineStateInstrumentation::PipelineStateInstrumentation(
    const std::unordered_map<ObjectKey, D3D12_DESCRIPTOR_HEAP_DESC>& descriptorHeaps,
    const std::unordered_map<ObjectKey, D3D12_ROOT_SIGNATURE_DESC2*>& rootSignatureDescs)
    : m_DescriptorHeaps(descriptorHeaps),
      m_RootSignatureDescs(rootSignatureDescs),
      m_PendingSize(std::make_shared<std::atomic<UINT64>>(0)) {}

PipelineStateInstrumentation::~PipelineStateInstrumentation() {
  ReleaseShaderAccessInstrumentation();
}

void PipelineStateInstrumentation::EnableShaderInstrumentation(ID3D12DeviceFactory* deviceFactory) {
  Microsoft::WRL::ComPtr<ID3D12Tools> tools;
  HRESULT hr = deviceFactory ? deviceFactory->GetConfigurationInterface(CLSID_D3D12Tools,
                                                                        IID_PPV_ARGS(&tools))
                             : D3D12GetInterface(CLSID_D3D12Tools, IID_PPV_ARGS(&tools));
  if (FAILED(hr) || !tools) {
    LOG_ERROR << "ShaderInstrumentation: D3D12 tools interface is not available (" << HrToString(hr)
              << "), shaders can't be instrumented";
    return;
  }
  // Changing it with a device already created removes the device
  if (!tools->ShaderInstrumentationEnabled()) {
    tools->EnableShaderInstrumentation(TRUE);
  }
  if (tools->ShaderInstrumentationEnabled()) {
    m_Enabled = true;
  } else {
    LOG_ERROR << "ShaderInstrumentation: D3D12 shader instrumentation can't be enabled, shaders "
                 "can't be instrumented";
  }
}

unsigned PipelineStateInstrumentation::GetDescriptorHeapSize(ObjectKey heapKey) const {
  auto it = m_DescriptorHeaps.find(heapKey);
  return it != m_DescriptorHeaps.end() ? it->second.NumDescriptors : 0;
}

void PipelineStateInstrumentation::AddRootSignature(ObjectKey key,
                                                    ID3D12RootSignature* rootSignature) {
  m_RootSignatureObjects[key] = rootSignature;
}

void PipelineStateInstrumentation::DestroyStateObject(ObjectKey key) {
  m_StateObjects.DestroyStateObject(key);
}

void PipelineStateInstrumentation::ResetCommandList(ObjectKey commandListKey) {
  m_CommandListBuffers.erase(commandListKey);
}

bool PipelineStateInstrumentation::GetStageShaders(const Pipeline& pipeline,
                                                   StageShaders& shaders,
                                                   std::string& error) const {
  if (pipeline.GraphicsDesc && !pipeline.Compute) {
    const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc = *pipeline.GraphicsDesc;
    shaders[D3D12_SHADER_VISIBILITY_VERTEX] = desc.VS;
    shaders[D3D12_SHADER_VISIBILITY_HULL] = desc.HS;
    shaders[D3D12_SHADER_VISIBILITY_DOMAIN] = desc.DS;
    shaders[D3D12_SHADER_VISIBILITY_GEOMETRY] = desc.GS;
    shaders[D3D12_SHADER_VISIBILITY_PIXEL] = desc.PS;
  } else if (pipeline.ComputeDesc && pipeline.Compute) {
    shaders[D3D12_SHADER_VISIBILITY_ALL] = pipeline.ComputeDesc->CS;
  } else if (pipeline.StreamDesc) {
    const D3D12_PIPELINE_STATE_STREAM_DESC& desc = *pipeline.StreamDesc;
    const bool compute = pipeline.Compute;
    if (!VisitPipelineStream(
            desc.pPipelineStateSubobjectStream, desc.SizeInBytes,
            [&shaders, compute](D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, void* data) {
              unsigned stage{};
              if (GetShaderStage(type, stage) &&
                  (stage == D3D12_SHADER_VISIBILITY_ALL) == compute) {
                shaders[stage] = *static_cast<CD3DX12_PIPELINE_STATE_STREAM_VS*>(data);
              }
            })) {
      error = "pipeline state has a subobject that is not supported";
      return false;
    }
  }
  for (const D3D12_SHADER_BYTECODE& shader : shaders) {
    if (shader.pShaderBytecode && shader.BytecodeLength) {
      return true;
    }
  }
  error = "pipeline state has no shaders for the command";
  return false;
}

void PipelineStateInstrumentation::BuildLayout(const Pipeline& pipeline,
                                               const StageShaders& shaders,
                                               ShaderAccesses& accesses) const {
  const D3D12_ROOT_SIGNATURE_DESC2& rootSignature = *pipeline.RootSignatureDesc;
  accesses.ResourceHeapDirectlyIndexed =
      (rootSignature.Flags & D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED) != 0;
  accesses.SamplerHeapDirectlyIndexed =
      (rootSignature.Flags & D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED) != 0;

  // The slot 0 collects the accesses out of the recorded registers
  UINT64 slots = 1;
  for (unsigned stage = 0; stage < shaders.size(); ++stage) {
    const D3D12_SHADER_BYTECODE& bytecode = shaders[stage];
    if (!bytecode.pShaderBytecode || !bytecode.BytecodeLength) {
      continue;
    }
    ShaderAccesses::Stage& info = accesses.Stages[stage];
    info.Present = true;
    if (!IsDxilShader(bytecode) && !IsDxbcShader(bytecode)) {
      info.Error = "not a DXIL or DXBC shader";
      continue;
    }
    info.Instrumented = true;

    // Registers a shader does not declare are not accessed by it. All the registers the root
    // signature binds are recorded if the declarations of the shader are not known.
    std::shared_ptr<const ShaderBindings> declared = ReflectShaderBindings(bytecode);
    const bool reflected = declared && declared->Valid;
    // If the shader can't be reflected, the root signature tells whether it can index the
    // descriptor heaps directly.
    info.ResourceHeapIndexing =
        reflected ? declared->ResourceHeapIndexing : accesses.ResourceHeapDirectlyIndexed;
    info.SamplerHeapIndexing =
        reflected ? declared->SamplerHeapIndexing : accesses.SamplerHeapDirectlyIndexed;

    std::map<RegisterKey, UINT64> boundRegisters;
    AddBoundRegisters(
        rootSignature,
        [&](D3D12_SHADER_VISIBILITY visibility) {
          return pipeline.Compute || visibility == D3D12_SHADER_VISIBILITY_ALL ||
                 visibility == stage;
        },
        [&](unsigned parameterIndex, unsigned rangeIndex,
            const D3D12_DESCRIPTOR_RANGE1&) -> UINT64 {
          // An unbounded range ends with the descriptor heap
          ObjectKey heapKey{};
          unsigned heapIndex{};
          if (!pipeline.Bindings->GetDescriptorTable(parameterIndex, heapKey, heapIndex)) {
            return 0;
          }
          const UINT64 start =
              static_cast<UINT64>(heapIndex) +
              GetDescriptorRangeOffset(rootSignature.pParameters[parameterIndex], rangeIndex);
          const UINT64 heapSize = GetDescriptorHeapSize(heapKey);
          return heapSize > start ? heapSize - start : 0;
        },
        boundRegisters);
    for (const auto& [key, registers] : boundRegisters) {
      UINT64 count = registers;
      if (reflected) {
        UINT64 declaredRegisters = 0;
        for (const ShaderBinding& binding : declared->Bindings) {
          if (binding.Type == key.first && binding.Space == key.second) {
            // BindCount 0 means unbounded
            const UINT64 end = binding.BindCount
                                   ? static_cast<UINT64>(binding.BindPoint) + binding.BindCount
                                   : UINT64_MAX;
            declaredRegisters = std::max(declaredRegisters, end);
          }
        }
        count = std::min(count, declaredRegisters);
      }
      if (!count) {
        continue;
      }
      if (!AddRegisterRange(key, count, slots, info)) {
        slots = UINT64_MAX;
        break;
      }
    }
    if (slots == UINT64_MAX) {
      break;
    }
    info.Replaced = !info.Ranges.empty() || info.ResourceHeapIndexing || info.SamplerHeapIndexing;
  }
  AssignHeapRecords(pipeline, slots, accesses);
}

void PipelineStateInstrumentation::BuildStateObjectLayout(const Pipeline& pipeline,
                                                          ShaderAccesses& accesses) const {
  const D3D12_ROOT_SIGNATURE_DESC2& rootSignature = *pipeline.RootSignatureDesc;
  accesses.ResourceHeapDirectlyIndexed =
      (rootSignature.Flags & D3D12_ROOT_SIGNATURE_FLAG_CBV_SRV_UAV_HEAP_DIRECTLY_INDEXED) != 0;
  accesses.SamplerHeapDirectlyIndexed =
      (rootSignature.Flags & D3D12_ROOT_SIGNATURE_FLAG_SAMPLER_HEAP_DIRECTLY_INDEXED) != 0;

  ShaderAccesses::Stage& info = accesses.Stages[D3D12_SHADER_VISIBILITY_ALL];
  info.Present = true;
  info.Instrumented = true;

  // If a library can't be reflected, the root signature tells whether its shaders can index
  // the descriptor heaps directly.
  std::vector<D3D12_SHADER_BYTECODE> libraries;
  pipeline.TrackedStateObject->GetLibraries(libraries);
  for (const D3D12_SHADER_BYTECODE& library : libraries) {
    std::shared_ptr<const ShaderBindings> declared = ReflectLibraryBindings(library);
    const bool reflected = declared && declared->Valid;
    info.ResourceHeapIndexing |=
        reflected ? declared->ResourceHeapIndexing : accesses.ResourceHeapDirectlyIndexed;
    info.SamplerHeapIndexing |=
        reflected ? declared->SamplerHeapIndexing : accesses.SamplerHeapDirectlyIndexed;
  }

  // Root parameters apply to all the shaders of a state object. An unbounded range is taken
  // to span the whole descriptor heap, wherever its descriptor table is bound.
  auto visible = [](D3D12_SHADER_VISIBILITY) { return true; };
  auto unboundedCount = [&](unsigned, unsigned, const D3D12_DESCRIPTOR_RANGE1& range) -> UINT64 {
    return GetDescriptorHeapSize(range.RangeType == D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER
                                     ? pipeline.SamplerHeapKey
                                     : pipeline.ResourceHeapKey);
  };
  std::map<RegisterKey, UINT64> registers;
  AddBoundRegisters(rootSignature, visible, unboundedCount, registers);
  // Registers bound by the local root signatures are recorded for all the shader records
  // together
  pipeline.TrackedStateObject->Visit([&](const StateObjectTracker::StateObject& stateObject) {
    const D3D12_STATE_OBJECT_DESC* desc = stateObject.Desc ? stateObject.Desc->Value : nullptr;
    if (!desc) {
      return;
    }
    for (const auto& [index, key] : stateObject.Desc->InterfaceKeysBySubobject) {
      if (index >= desc->NumSubobjects ||
          desc->pSubobjects[index].Type != D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE) {
        continue;
      }
      auto it = m_RootSignatureDescs.find(key);
      if (it != m_RootSignatureDescs.end()) {
        AddBoundRegisters(*it->second, visible, unboundedCount, registers);
      }
    }
  });

  // The slot 0 collects the accesses out of the recorded registers
  UINT64 slots = 1;
  for (const auto& [key, count] : registers) {
    if (count && !AddRegisterRange(key, count, slots, info)) {
      slots = UINT64_MAX;
      break;
    }
  }
  info.Replaced = !info.Ranges.empty() || info.ResourceHeapIndexing || info.SamplerHeapIndexing;
  AssignHeapRecords(pipeline, slots, accesses);
}

void PipelineStateInstrumentation::AssignHeapRecords(const Pipeline& pipeline,
                                                     UINT64 slots,
                                                     ShaderAccesses& accesses) const {
  // Records of the descriptor heaps follow the slots. The first record of a heap collects the
  // accesses out of the heap, so a stage has it even if its shader does not index the heap.
  UINT64 size = slots == UINT64_MAX ? UINT64_MAX : slots * ShaderAccessSlotSize;
  for (unsigned stage = 0; stage < accesses.Stages.size() && size <= MaxBufferSize; ++stage) {
    ShaderAccesses::Stage& info = accesses.Stages[stage];
    if (!info.Replaced) {
      continue;
    }
    const UINT64 resourceRecords =
        1 + (info.ResourceHeapIndexing ? GetDescriptorHeapSize(pipeline.ResourceHeapKey) : 0);
    const UINT64 samplerRecords =
        1 + (info.SamplerHeapIndexing ? GetDescriptorHeapSize(pipeline.SamplerHeapKey) : 0);
    const UINT64 end = size + (resourceRecords + samplerRecords) * ShaderAccessRecordSize;
    if (end > MaxBufferSize) {
      size = UINT64_MAX;
      break;
    }
    info.ResourceHeapOffset = static_cast<unsigned>(size);
    info.ResourceHeapRecords = static_cast<unsigned>(resourceRecords);
    info.SamplerHeapOffset = static_cast<unsigned>(size + resourceRecords * ShaderAccessRecordSize);
    info.SamplerHeapRecords = static_cast<unsigned>(samplerRecords);
    size = end;
  }
  if (size > MaxBufferSize) {
    accesses.Error = "buffer for recording the accesses exceeds " +
                     std::to_string(MaxBufferSize / (1024 * 1024)) +
                     " MB, too many descriptors can be accessed";
    return;
  }
  accesses.BufferSize = static_cast<unsigned>(size);
  accesses.SlotsSize = static_cast<unsigned>(slots * ShaderAccessSlotSize);
}

const PipelineStateInstrumentation::RootSignature& PipelineStateInstrumentation::GetRootSignature(
    ID3D12Device* device, ObjectKey key, const D3D12_ROOT_SIGNATURE_DESC2& source) {
  auto it = m_RootSignatures.find(key);
  if (it != m_RootSignatures.end()) {
    return it->second;
  }
  RootSignature& rootSignature = m_RootSignatures[key];

  unsigned cost = 0;
  for (unsigned i = 0; i < source.NumParameters; ++i) {
    const D3D12_ROOT_PARAMETER1& parameter = source.pParameters[i];
    if (parameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
      cost += 1;
    } else if (parameter.ParameterType == D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS) {
      cost += parameter.Constants.Num32BitValues;
    } else {
      cost += RootDescriptorCost;
    }
  }
  if (cost + RootDescriptorCost > MaxRootSignatureCost) {
    rootSignature.Error = "root signature has no room for the buffer of instrumented shaders";
    return rootSignature;
  }

  std::vector<D3D12_ROOT_PARAMETER1> parameters(source.pParameters,
                                                source.pParameters + source.NumParameters);
  D3D12_ROOT_PARAMETER1 buffer{};
  buffer.ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
  buffer.Descriptor.ShaderRegister = ShaderAccessBufferRegister;
  buffer.Descriptor.RegisterSpace = ShaderAccessBufferRegisterSpace;
  buffer.Descriptor.Flags = D3D12_ROOT_DESCRIPTOR_FLAG_DATA_VOLATILE;
  buffer.ShaderVisibility = D3D12_SHADER_VISIBILITY_ALL;
  parameters.push_back(buffer);

  D3D12_VERSIONED_ROOT_SIGNATURE_DESC desc{};
  desc.Version = D3D_ROOT_SIGNATURE_VERSION_1_2;
  desc.Desc_1_2 = source;
  desc.Desc_1_2.NumParameters = static_cast<UINT>(parameters.size());
  desc.Desc_1_2.pParameters = parameters.data();
  // Instrumented shaders of all the stages access the buffer
  desc.Desc_1_2.Flags &= ~(D3D12_ROOT_SIGNATURE_FLAG_DENY_VERTEX_SHADER_ROOT_ACCESS |
                           D3D12_ROOT_SIGNATURE_FLAG_DENY_HULL_SHADER_ROOT_ACCESS |
                           D3D12_ROOT_SIGNATURE_FLAG_DENY_DOMAIN_SHADER_ROOT_ACCESS |
                           D3D12_ROOT_SIGNATURE_FLAG_DENY_GEOMETRY_SHADER_ROOT_ACCESS |
                           D3D12_ROOT_SIGNATURE_FLAG_DENY_PIXEL_SHADER_ROOT_ACCESS |
                           D3D12_ROOT_SIGNATURE_FLAG_DENY_AMPLIFICATION_SHADER_ROOT_ACCESS |
                           D3D12_ROOT_SIGNATURE_FLAG_DENY_MESH_SHADER_ROOT_ACCESS);

  Microsoft::WRL::ComPtr<ID3DBlob> blob;
  Microsoft::WRL::ComPtr<ID3DBlob> errors;
  Microsoft::WRL::ComPtr<ID3D12DeviceConfiguration> configuration;
  HRESULT hr = SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&configuration)))
                   ? configuration->SerializeVersionedRootSignature(&desc, &blob, &errors)
                   : D3D12SerializeVersionedRootSignature(&desc, &blob, &errors);
  if (FAILED(hr) || !blob) {
    rootSignature.Error = "serialization of the root signature for instrumented shaders failed " +
                          HrToString(hr) + " " + BlobToString(errors.Get());
    return rootSignature;
  }
  hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                   IID_PPV_ARGS(&rootSignature.Object));
  if (FAILED(hr)) {
    rootSignature.Object.Reset();
    rootSignature.Error =
        "creation of the root signature for instrumented shaders failed " + HrToString(hr);
    return rootSignature;
  }
  rootSignature.BufferParameterIndex = source.NumParameters;
  return rootSignature;
}

const PipelineStateInstrumentation::PipelineState& PipelineStateInstrumentation::GetPipelineState(
    ID3D12Device* device,
    const Pipeline& pipeline,
    const InstrumentedShaders& shaders,
    const ShaderAccesses& accesses,
    ID3D12RootSignature* rootSignature) {
  std::string key =
      std::to_string(pipeline.PipelineStateKey) + "_" + std::to_string(pipeline.RootSignatureKey);
  for (unsigned stage = 0; stage < shaders.size(); ++stage) {
    if (shaders[stage]) {
      key += "_" + std::to_string(stage) + ":" + accesses.GetPassConfig(stage);
    }
  }
  auto it = m_PipelineStates.find(key);
  if (it != m_PipelineStates.end()) {
    return it->second;
  }
  PipelineState& pipelineState = m_PipelineStates[key];

  auto replace = [&shaders](D3D12_SHADER_BYTECODE& bytecode, unsigned stage) {
    if (shaders[stage]) {
      bytecode.pShaderBytecode = shaders[stage]->Bytecode.data();
      bytecode.BytecodeLength = shaders[stage]->Bytecode.size();
    }
  };

  HRESULT hr = E_FAIL;
  if (pipeline.GraphicsDesc && !pipeline.Compute) {
    D3D12_GRAPHICS_PIPELINE_STATE_DESC desc = *pipeline.GraphicsDesc;
    desc.pRootSignature = rootSignature;
    desc.CachedPSO = {};
    replace(desc.VS, D3D12_SHADER_VISIBILITY_VERTEX);
    replace(desc.HS, D3D12_SHADER_VISIBILITY_HULL);
    replace(desc.DS, D3D12_SHADER_VISIBILITY_DOMAIN);
    replace(desc.GS, D3D12_SHADER_VISIBILITY_GEOMETRY);
    replace(desc.PS, D3D12_SHADER_VISIBILITY_PIXEL);
    hr = device->CreateGraphicsPipelineState(&desc, IID_PPV_ARGS(&pipelineState.Object));
  } else if (pipeline.ComputeDesc && pipeline.Compute) {
    D3D12_COMPUTE_PIPELINE_STATE_DESC desc = *pipeline.ComputeDesc;
    desc.pRootSignature = rootSignature;
    desc.CachedPSO = {};
    replace(desc.CS, D3D12_SHADER_VISIBILITY_ALL);
    hr = device->CreateComputePipelineState(&desc, IID_PPV_ARGS(&pipelineState.Object));
  } else if (pipeline.StreamDesc) {
    // A copy of the stream, its subobjects keep pointing to the data of the original one
    const uint8_t* source =
        static_cast<const uint8_t*>(pipeline.StreamDesc->pPipelineStateSubobjectStream);
    std::vector<uint8_t> stream(source, source + pipeline.StreamDesc->SizeInBytes);
    bool rootSignatureSet = false;
    VisitPipelineStream(stream.data(), stream.size(),
                        [&](D3D12_PIPELINE_STATE_SUBOBJECT_TYPE type, void* data) {
                          unsigned stage{};
                          if (type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_ROOT_SIGNATURE) {
                            ID3D12RootSignature*& object =
                                *static_cast<CD3DX12_PIPELINE_STATE_STREAM_ROOT_SIGNATURE*>(data);
                            object = rootSignature;
                            rootSignatureSet = true;
                          } else if (type == D3D12_PIPELINE_STATE_SUBOBJECT_TYPE_CACHED_PSO) {
                            D3D12_CACHED_PIPELINE_STATE& cached =
                                *static_cast<CD3DX12_PIPELINE_STATE_STREAM_CACHED_PSO*>(data);
                            cached = {};
                          } else if (GetShaderStage(type, stage)) {
                            replace(*static_cast<CD3DX12_PIPELINE_STATE_STREAM_VS*>(data), stage);
                          }
                        });
    Microsoft::WRL::ComPtr<ID3D12Device2> device2;
    if (!rootSignatureSet) {
      pipelineState.Error = "pipeline state is created without a root signature object";
      return pipelineState;
    }
    if (FAILED(device->QueryInterface(IID_PPV_ARGS(&device2)))) {
      pipelineState.Error = "ID3D12Device2 is not available";
      return pipelineState;
    }
    D3D12_PIPELINE_STATE_STREAM_DESC desc{};
    desc.SizeInBytes = stream.size();
    desc.pPipelineStateSubobjectStream = stream.data();
    hr = device2->CreatePipelineState(&desc, IID_PPV_ARGS(&pipelineState.Object));
  }
  if (FAILED(hr)) {
    pipelineState.Object.Reset();
    pipelineState.Error =
        "creation of the pipeline state with instrumented shaders failed " + HrToString(hr);
  }
  return pipelineState;
}

bool PipelineStateInstrumentation::GetCommandSignature(
    ID3D12Device* device,
    const Pipeline& pipeline,
    ID3D12RootSignature* rootSignature,
    Microsoft::WRL::ComPtr<ID3D12CommandSignature>& commandSignature,
    std::string& error) {
  // A command signature that sets no root arguments is not tied to a root signature
  if (!pipeline.CommandSignatureDesc || !SetsRootArguments(*pipeline.CommandSignatureDesc)) {
    return true;
  }
  const auto key = std::make_pair(pipeline.CommandSignatureKey, pipeline.RootSignatureKey);
  auto it = m_CommandSignatures.find(key);
  if (it == m_CommandSignatures.end()) {
    it = m_CommandSignatures.emplace(key, CommandSignature{}).first;
    CommandSignature& created = it->second;
    // The root parameters the arguments set keep their indices, as the buffer of instrumented
    // shaders is bound to a root parameter added after them
    HRESULT hr = device->CreateCommandSignature(pipeline.CommandSignatureDesc, rootSignature,
                                                IID_PPV_ARGS(&created.Object));
    if (FAILED(hr)) {
      created.Object.Reset();
      created.Error =
          "creation of the command signature for instrumented shaders failed " + HrToString(hr);
    }
  }
  if (!it->second.Object) {
    error = it->second.Error;
    return false;
  }
  commandSignature = it->second.Object;
  return true;
}

Microsoft::WRL::ComPtr<ID3D12Resource> PipelineStateInstrumentation::CreateBuffer(
    ID3D12Device* device,
    UINT64 size,
    D3D12_RESOURCE_FLAGS flags,
    D3D12_RESOURCE_STATES state,
    std::string& error) const {
  // Created zeroed
  D3D12_HEAP_PROPERTIES heapProperties{};
  heapProperties.Type = D3D12_HEAP_TYPE_DEFAULT;
  heapProperties.CreationNodeMask = 1;
  heapProperties.VisibleNodeMask = 1;
  D3D12_RESOURCE_DESC bufferDesc{};
  bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  bufferDesc.Width = size;
  bufferDesc.Height = 1;
  bufferDesc.DepthOrArraySize = 1;
  bufferDesc.MipLevels = 1;
  bufferDesc.SampleDesc.Count = 1;
  bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  bufferDesc.Flags = flags;
  Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
  HRESULT hr = device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                               state, nullptr, IID_PPV_ARGS(&buffer));
  if (FAILED(hr)) {
    buffer.Reset();
    error = "creation of the buffer for recording the accesses failed " + HrToString(hr);
  }
  return buffer;
}

bool PipelineStateInstrumentation::FitsMemoryBudget(ShaderAccesses& accesses) {
  constexpr UINT64 megabyte = 1024 * 1024;
  if (!m_MemoryBudget) {
    // The packed accesses of the commands are read back into system memory
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    if (GlobalMemoryStatusEx(&status)) {
      m_MemoryBudget = std::max<UINT64>(status.ullAvailPhys / 2, 1);
      LOG_INFO << "ShaderInstrumentation: accesses recorded by instrumented shaders are "
                  "kept up to "
               << m_MemoryBudget / megabyte << " MB, a half of the available memory";
    } else {
      m_MemoryBudget = UINT64_MAX;
    }
  }
  const UINT64 size = accesses.GetPackedSize();
  if (size <= m_MemoryBudget && m_PendingSize->load() <= m_MemoryBudget - size) {
    return true;
  }
  accesses.Error = "accesses recorded for the commands not dumped yet would exceed the memory "
                   "budget of " +
                   std::to_string(m_MemoryBudget / megabyte) + " MB, dump fewer commands at a time";
  return false;
}

bool PipelineStateInstrumentation::GrowBuffer(ID3D12Device* device,
                                              CommandListBuffer& buffer,
                                              UINT64 size,
                                              std::string& error) const {
  if (buffer.Object && buffer.Size >= size) {
    return true;
  }
  // Doubled, so that commands recording a bit more one after another do not get a buffer each
  const UINT64 grownSize = std::min(MaxBufferSize, std::max<UINT64>(size, 2 * buffer.Size));
  Microsoft::WRL::ComPtr<ID3D12Resource> object =
      CreateBuffer(device, grownSize, D3D12_RESOURCE_FLAG_ALLOW_UNORDERED_ACCESS,
                   D3D12_RESOURCE_STATE_UNORDERED_ACCESS, error);
  if (!object) {
    return false;
  }
  // The commands recorded so far keep the buffer they use
  buffer.Object = object;
  buffer.Size = grownSize;
  return true;
}

bool PipelineStateInstrumentation::AcquireBuffers(
    ID3D12Device* device,
    ObjectKey commandListKey,
    ShaderAccesses& accesses,
    Microsoft::WRL::ComPtr<ID3D12Resource>& buffer,
    Microsoft::WRL::ComPtr<ID3D12Resource>& packedBuffer) {
  if (!m_ZeroBuffer) {
    // A buffer in the common state is promoted to a copy source by the copy itself
    m_ZeroBuffer = CreateBuffer(device, ZeroBufferSize, D3D12_RESOURCE_FLAG_NONE,
                                D3D12_RESOURCE_STATE_COMMON, accesses.Error);
    if (!m_ZeroBuffer) {
      return false;
    }
  }
  CommandListBuffers& buffers = m_CommandListBuffers[commandListKey];
  if (!GrowBuffer(device, buffers.Accesses, accesses.BufferSize, accesses.Error) ||
      !GrowBuffer(device, buffers.PackedAccesses, accesses.GetPackedSize(), accesses.Error)) {
    return false;
  }
  accesses.Reservation =
      std::make_shared<BufferReservation>(m_PendingSize, accesses.GetPackedSize());
  buffer = buffers.Accesses.Object;
  packedBuffer = buffers.PackedAccesses.Object;
  return true;
}

void PipelineStateInstrumentation::ClearBuffer(ID3D12GraphicsCommandList* commandList,
                                               ID3D12Resource* buffer,
                                               UINT64 size) const {
  ResourceStateEnhanced state(commandList, buffer,
                              BarrierState(D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
  state.SetState(D3D12_RESOURCE_STATE_COPY_DEST);
  for (UINT64 offset = 0; offset < size; offset += ZeroBufferSize) {
    commandList->CopyBufferRegion(buffer, offset, m_ZeroBuffer.Get(), 0,
                                  std::min(ZeroBufferSize, size - offset));
  }
  state.RevertState();
}

PipelineStateInstrumentation::Command PipelineStateInstrumentation::Begin(
    ID3D12GraphicsCommandList* commandList, ObjectKey commandListKey, const Pipeline& pipeline) {
  Command command{};
  command.State = pipeline;
  command.Accesses = std::make_shared<ShaderAccesses>();
  ShaderAccesses& accesses = *command.Accesses;
  accesses.Compute = pipeline.Compute;
  accesses.ResourceHeapKey = pipeline.ResourceHeapKey;
  accesses.SamplerHeapKey = pipeline.SamplerHeapKey;

  if (!m_Enabled) {
    accesses.Error = "D3D12 shader instrumentation is not enabled";
    return command;
  }
  if (commandList->GetType() == D3D12_COMMAND_LIST_TYPE_BUNDLE) {
    accesses.Error = "commands of bundles are not supported";
    return command;
  }
  if (!pipeline.PipelineState ||
      (!pipeline.GraphicsDesc && !pipeline.ComputeDesc && !pipeline.StreamDesc)) {
    accesses.Error = "pipeline state of the command is not known";
    return command;
  }
  if (!pipeline.RootSignature || !pipeline.RootSignatureDesc || !pipeline.Bindings) {
    accesses.Error = "root signature of the command is not known";
    return command;
  }
  StageShaders stageShaders{};
  if (!GetStageShaders(pipeline, stageShaders, accesses.Error)) {
    return command;
  }
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  if (FAILED(commandList->GetDevice(IID_PPV_ARGS(&device)))) {
    accesses.Error = "device of the command list is not available";
    return command;
  }

  BuildLayout(pipeline, stageShaders, accesses);
  if (!accesses.Error.empty()) {
    return command;
  }

  InstrumentedShaders shaders{};
  bool replaced = false;
  for (unsigned stage = 0; stage < stageShaders.size(); ++stage) {
    ShaderAccesses::Stage& info = accesses.Stages[stage];
    if (!info.Replaced) {
      continue;
    }
    auto shader = InstrumentShaderAccesses(stageShaders[stage], accesses.GetPassConfig(stage));
    if (!shader || shader->Bytecode.empty()) {
      info.Replaced = false;
      info.Instrumented = false;
      info.Error = shader ? shader->Error : "shader is not available";
      continue;
    }
    shaders[stage] = shader;
    replaced = true;
  }
  if (!replaced) {
    if (accesses.GetTrackedStages()) {
      // Shaders that access nothing need no instrumentation
      accesses.Ready = true;
    } else {
      accesses.Error = "no shader of the pipeline state can be instrumented";
      for (unsigned stage = 0; stage < accesses.Stages.size(); ++stage) {
        if (accesses.Stages[stage].Present) {
          accesses.Error +=
              " - " + accesses.GetStageNames(1u << stage) + ": " + accesses.Stages[stage].Error;
        }
      }
    }
    return command;
  }
  // A pipeline state can't have both DXBC and DXIL shaders, so the DXBC shaders that are not
  // instrumented are converted to DXIL as well
  for (unsigned stage = 0; stage < stageShaders.size(); ++stage) {
    if (shaders[stage] || !IsDxbcShader(stageShaders[stage])) {
      continue;
    }
    auto shader = ConvertShaderToDxil(stageShaders[stage]);
    if (!shader || shader->Bytecode.empty()) {
      accesses.Error = "pipeline state with instrumented shaders can't be created - " +
                       accesses.GetStageNames(1u << stage) + ": " +
                       (shader ? shader->Error : "shader is not available");
      return command;
    }
    shaders[stage] = shader;
  }
  if (!FitsMemoryBudget(accesses) || !m_Packing.Initialize(device.Get(), accesses.Error)) {
    return command;
  }

  const RootSignature& rootSignature =
      GetRootSignature(device.Get(), pipeline.RootSignatureKey, *pipeline.RootSignatureDesc);
  if (!rootSignature.Object) {
    accesses.Error = rootSignature.Error;
    return command;
  }
  const PipelineState& pipelineState =
      GetPipelineState(device.Get(), pipeline, shaders, accesses, rootSignature.Object.Get());
  if (!pipelineState.Object) {
    accesses.Error = pipelineState.Error;
    return command;
  }
  Microsoft::WRL::ComPtr<ID3D12CommandSignature> commandSignature;
  if (!GetCommandSignature(device.Get(), pipeline, rootSignature.Object.Get(), commandSignature,
                           accesses.Error)) {
    return command;
  }

  Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
  Microsoft::WRL::ComPtr<ID3D12Resource> packedBuffer;
  if (!AcquireBuffers(device.Get(), commandListKey, accesses, buffer, packedBuffer)) {
    return command;
  }

  // Root arguments are lost with the change of the root signature
  commandList->SetPipelineState(pipelineState.Object.Get());
  if (pipeline.Compute) {
    commandList->SetComputeRootSignature(rootSignature.Object.Get());
    pipeline.Bindings->Apply(commandList, true);
    commandList->SetComputeRootUnorderedAccessView(rootSignature.BufferParameterIndex,
                                                   buffer->GetGPUVirtualAddress());
  } else {
    commandList->SetGraphicsRootSignature(rootSignature.Object.Get());
    pipeline.Bindings->Apply(commandList, false);
    commandList->SetGraphicsRootUnorderedAccessView(rootSignature.BufferParameterIndex,
                                                    buffer->GetGPUVirtualAddress());
  }
  command.Buffer = buffer;
  command.PackedBuffer = packedBuffer;
  command.CommandSignature = commandSignature;
  return command;
}

PipelineStateInstrumentation::Command PipelineStateInstrumentation::BeginDispatchRays(
    ID3D12GraphicsCommandList* commandList,
    ObjectKey commandListKey,
    const Pipeline& pipeline,
    const D3D12_DISPATCH_RAYS_DESC& desc,
    const D3D12_DISPATCH_RAYS_DESC& streamDesc,
    const std::vector<std::wstring>& exportNames) {
  Command command{};
  command.State = pipeline;
  command.Accesses = std::make_shared<ShaderAccesses>();
  ShaderAccesses& accesses = *command.Accesses;
  accesses.Compute = true;
  accesses.Raytracing = true;
  accesses.ResourceHeapKey = pipeline.ResourceHeapKey;
  accesses.SamplerHeapKey = pipeline.SamplerHeapKey;

  if (!m_Enabled) {
    accesses.Error = "D3D12 shader instrumentation is not enabled";
    return command;
  }
  if (!pipeline.TrackedStateObject || !pipeline.StateObject) {
    accesses.Error = "state object of the command is not known";
    return command;
  }
  if (!pipeline.RootSignature || !pipeline.RootSignatureDesc || !pipeline.Bindings) {
    accesses.Error = "root signature of the command is not known";
    return command;
  }

  // The shader identifiers are replaced in place, which is possible only in the copies of the
  // shader tables made to patch them for the replay. A shader table still at its address from
  // the stream is not such a copy.
  struct Table {
    D3D12_GPU_VIRTUAL_ADDRESS Start{};
    D3D12_GPU_VIRTUAL_ADDRESS StreamStart{};
    UINT64 Size{};
  };
  const Table tables[] = {
      {desc.RayGenerationShaderRecord.StartAddress,
       streamDesc.RayGenerationShaderRecord.StartAddress,
       desc.RayGenerationShaderRecord.SizeInBytes},
      {desc.MissShaderTable.StartAddress, streamDesc.MissShaderTable.StartAddress,
       desc.MissShaderTable.SizeInBytes},
      {desc.HitGroupTable.StartAddress, streamDesc.HitGroupTable.StartAddress,
       desc.HitGroupTable.SizeInBytes},
      {desc.CallableShaderTable.StartAddress, streamDesc.CallableShaderTable.StartAddress,
       desc.CallableShaderTable.SizeInBytes}};
  for (const Table& table : tables) {
    if (table.Start && table.Size && table.Start == table.StreamStart) {
      accesses.Error = "shader tables of the command are not replaced by copies patched for the "
                       "replay, their shader identifiers can't be replaced";
      return command;
    }
  }

  Microsoft::WRL::ComPtr<ID3D12Device> device;
  Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> commandList4;
  if (FAILED(commandList->GetDevice(IID_PPV_ARGS(&device))) ||
      FAILED(commandList->QueryInterface(IID_PPV_ARGS(&commandList4)))) {
    accesses.Error = "device or raytracing interface of the command list is not available";
    return command;
  }

  BuildStateObjectLayout(pipeline, accesses);
  if (!accesses.Error.empty()) {
    return command;
  }
  ShaderAccesses::Stage& stage = accesses.Stages[D3D12_SHADER_VISIBILITY_ALL];
  if (!stage.Replaced) {
    // Shaders that access nothing need no instrumentation
    accesses.Ready = true;
    return command;
  }
  if (!FitsMemoryBudget(accesses) || !m_Packing.Initialize(device.Get(), accesses.Error)) {
    return command;
  }

  StateObjectInstrumentation::RootSignatures rootSignatures;
  rootSignatures.GetGlobal = [this, &device](ObjectKey key,
                                             std::string& error) -> ID3D12RootSignature* {
    auto it = m_RootSignatureDescs.find(key);
    if (it == m_RootSignatureDescs.end()) {
      error = "global root signature O" + std::to_string(key) + " of the state object is not known";
      return nullptr;
    }
    const RootSignature& rootSignature = GetRootSignature(device.Get(), key, *it->second);
    if (!rootSignature.Object) {
      error = rootSignature.Error;
    }
    return rootSignature.Object.Get();
  };
  rootSignatures.GetLocal = [this](ObjectKey key) -> ID3D12RootSignature* {
    auto it = m_RootSignatureObjects.find(key);
    return it != m_RootSignatureObjects.end() ? it->second.Get() : nullptr;
  };
  const StateObjectInstrumentation::StateObject& stateObject = m_StateObjects.GetStateObject(
      device.Get(), *pipeline.TrackedStateObject,
      accesses.GetPassConfig(D3D12_SHADER_VISIBILITY_ALL), rootSignatures);
  if (!stateObject.Object) {
    accesses.Error = stateObject.Error;
    return command;
  }
  if (!stateObject.InstrumentedLibraries) {
    if (stateObject.Notes.empty()) {
      // Shaders that access nothing need no instrumentation
      accesses.Ready = true;
      return command;
    }
    accesses.Error =
        "no DXIL library of the state object can be instrumented - " + stateObject.Notes.front();
    return command;
  }
  accesses.Notes = stateObject.Notes;
  stage.Partial = !stateObject.Notes.empty();

  const RootSignature& rootSignature =
      GetRootSignature(device.Get(), pipeline.RootSignatureKey, *pipeline.RootSignatureDesc);
  if (!rootSignature.Object) {
    accesses.Error = rootSignature.Error;
    return command;
  }
  Microsoft::WRL::ComPtr<ID3D12CommandSignature> commandSignature;
  if (!GetCommandSignature(device.Get(), pipeline, rootSignature.Object.Get(), commandSignature,
                           accesses.Error)) {
    return command;
  }
  Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
  Microsoft::WRL::ComPtr<ID3D12Resource> packedBuffer;
  if (!AcquireBuffers(device.Get(), commandListKey, accesses, buffer, packedBuffer)) {
    return command;
  }
  if (!m_StateObjects.PatchShaderTables(commandList, device.Get(), pipeline.StateObject,
                                        stateObject.Object.Get(), exportNames, desc,
                                        command.KeepAlive, accesses.Error)) {
    // Nothing is recorded
    accesses.Reservation.reset();
    return command;
  }

  // Root arguments are lost with the change of the root signature
  commandList4->SetPipelineState1(stateObject.Object.Get());
  commandList->SetComputeRootSignature(rootSignature.Object.Get());
  pipeline.Bindings->Apply(commandList, true);
  commandList->SetComputeRootUnorderedAccessView(rootSignature.BufferParameterIndex,
                                                 buffer->GetGPUVirtualAddress());
  command.KeepAlive.push_back(stateObject.Object);
  command.Buffer = buffer;
  command.PackedBuffer = packedBuffer;
  command.CommandSignature = commandSignature;
  return command;
}

void PipelineStateInstrumentation::End(ID3D12GraphicsCommandList* commandList,
                                       Command& command,
                                       ShaderAccessesReadback& readback,
                                       const RootArguments* bindings) {
  if (!command.Buffer) {
    return;
  }
  const Pipeline& pipeline = command.State;
  // Replaces the pipeline state and the compute root signature, so done before they are set back
  m_Packing.Pack(commandList, command.Buffer.Get(), command.PackedBuffer.Get(), *command.Accesses);

  if (pipeline.StateObject) {
    Microsoft::WRL::ComPtr<ID3D12GraphicsCommandList4> commandList4;
    if (SUCCEEDED(commandList->QueryInterface(IID_PPV_ARGS(&commandList4)))) {
      commandList4->SetPipelineState1(pipeline.StateObject);
    }
  } else {
    commandList->SetPipelineState(pipeline.PipelineState);
  }
  if (pipeline.Compute) {
    commandList->SetComputeRootSignature(pipeline.RootSignature);
  } else {
    commandList->SetGraphicsRootSignature(pipeline.RootSignature);
  }
  (bindings ? bindings : pipeline.Bindings)->Apply(commandList, pipeline.Compute);
  if (!pipeline.Compute && pipeline.ComputeRootSignature) {
    commandList->SetComputeRootSignature(pipeline.ComputeRootSignature);
    if (pipeline.ComputeBindings) {
      pipeline.ComputeBindings->Apply(commandList, true);
    }
  }

  // The staged copy keeps only the packed buffer alive
  command.KeepAlive.push_back(command.Buffer);
  readback.StageShaderAccesses(commandList, command.PackedBuffer.Get(),
                               BarrierState(D3D12_RESOURCE_STATE_UNORDERED_ACCESS),
                               command.Accesses, std::move(command.KeepAlive));
  // The commands recorded next into the command list record into the same buffer
  ClearBuffer(commandList, command.Buffer.Get(), command.Accesses->BufferSize);
  command.Buffer.Reset();
  command.PackedBuffer.Reset();
}

} // namespace DirectX
} // namespace gits
