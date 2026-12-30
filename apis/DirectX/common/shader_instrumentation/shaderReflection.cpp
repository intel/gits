// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "shaderReflection.h"
#include "log.h"

#include <wrl/client.h>
#include <dxcapi.h>
#include <d3dcompiler.h>
#include <d3d12shader.h>
#include <d3dx12/d3dx12_pipeline_state_stream.h>

#include <algorithm>
#include <string_view>
#include <unordered_map>
#include <mutex>

namespace gits {
namespace DirectX {

namespace {

Microsoft::WRL::ComPtr<IDxcUtils> g_DxcUtils;

HRESULT CreateDxcUtils(IDxcUtils** utils) {
  // dxcompiler.dll is delay loaded, guard against missing dll
  __try {
    return DxcCreateInstance(CLSID_DxcUtils, __uuidof(IDxcUtils), reinterpret_cast<void**>(utils));
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return E_FAIL;
  }
}

IDxcUtils* GetDxcUtils() {
  static bool initialized = false;
  if (!initialized) {
    initialized = true;
    HRESULT hr = CreateDxcUtils(g_DxcUtils.ReleaseAndGetAddressOf());
    if (FAILED(hr)) {
      LOG_ERROR << "ShaderReflection: Failed to create DXC utils instance";
      g_DxcUtils.Reset();
    }
  }
  return g_DxcUtils.Get();
}

Microsoft::WRL::ComPtr<ID3D12ShaderReflection> CreateReflection(
    const D3D12_SHADER_BYTECODE& bytecode) {
  Microsoft::WRL::ComPtr<ID3D12ShaderReflection> reflection;
  if (IDxcUtils* utils = GetDxcUtils()) {
    DxcBuffer buffer{};
    buffer.Ptr = bytecode.pShaderBytecode;
    buffer.Size = bytecode.BytecodeLength;
    buffer.Encoding = 0;
    if (SUCCEEDED(utils->CreateReflection(&buffer, IID_PPV_ARGS(&reflection))) && reflection) {
      return reflection;
    }
    reflection.Reset();
  }
  // DXBC fallback
  if (SUCCEEDED(D3DReflect(bytecode.pShaderBytecode, bytecode.BytecodeLength,
                           IID_PPV_ARGS(&reflection)))) {
    return reflection;
  }
  return nullptr;
}

D3D12_DESCRIPTOR_RANGE_TYPE ToRangeType(D3D_SHADER_INPUT_TYPE type) {
  switch (type) {
  case D3D_SIT_CBUFFER:
    return D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
  case D3D_SIT_SAMPLER:
    return D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
  case D3D_SIT_UAV_RWTYPED:
  case D3D_SIT_UAV_RWSTRUCTURED:
  case D3D_SIT_UAV_RWBYTEADDRESS:
  case D3D_SIT_UAV_APPEND_STRUCTURED:
  case D3D_SIT_UAV_CONSUME_STRUCTURED:
  case D3D_SIT_UAV_RWSTRUCTURED_WITH_COUNTER:
  case D3D_SIT_UAV_FEEDBACKTEXTURE:
    return D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
  default:
    return D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
  }
}

ShaderBinding ToShaderBinding(const D3D12_SHADER_INPUT_BIND_DESC& bindDesc) {
  ShaderBinding binding{};
  binding.Type = ToRangeType(bindDesc.Type);
  binding.Space = bindDesc.Space;
  binding.BindPoint = bindDesc.BindPoint;
  binding.BindCount = bindDesc.BindCount == UINT_MAX ? 0 : bindDesc.BindCount;
  binding.AccelerationStructure = bindDesc.Type == D3D_SIT_RTACCELERATIONSTRUCTURE;
  return binding;
}

std::shared_ptr<const ShaderBindings> Reflect(const D3D12_SHADER_BYTECODE& bytecode) {
  auto bindings = std::make_shared<ShaderBindings>();
  Microsoft::WRL::ComPtr<ID3D12ShaderReflection> reflection = CreateReflection(bytecode);
  if (!reflection) {
    LOG_ERROR << "ShaderReflection: Shader reflection failed - all bindings treated as used";
    return bindings;
  }
  D3D12_SHADER_DESC desc{};
  if (FAILED(reflection->GetDesc(&desc))) {
    LOG_ERROR << "ShaderReflection: Shader reflection GetDesc failed";
    return bindings;
  }
  UINT64 flags = reflection->GetRequiresFlags();
  bindings->ResourceHeapIndexing = flags & D3D_SHADER_REQUIRES_RESOURCE_DESCRIPTOR_HEAP_INDEXING;
  bindings->SamplerHeapIndexing = flags & D3D_SHADER_REQUIRES_SAMPLER_DESCRIPTOR_HEAP_INDEXING;

  for (unsigned i = 0; i < desc.BoundResources; ++i) {
    D3D12_SHADER_INPUT_BIND_DESC bindDesc{};
    if (FAILED(reflection->GetResourceBindingDesc(i, &bindDesc))) {
      LOG_ERROR << "ShaderReflection: Shader reflection GetResourceBindingDesc failed - all "
                   "bindings treated as used";
      bindings->Bindings.clear();
      return bindings;
    }
    bindings->Bindings.push_back(ToShaderBinding(bindDesc));
  }
  bindings->Valid = true;
  return bindings;
}

std::shared_ptr<const ShaderBindings> ReflectLibrary(const D3D12_SHADER_BYTECODE& bytecode) {
  auto bindings = std::make_shared<ShaderBindings>();
  Microsoft::WRL::ComPtr<ID3D12LibraryReflection> reflection;
  if (IDxcUtils* utils = GetDxcUtils()) {
    DxcBuffer buffer{};
    buffer.Ptr = bytecode.pShaderBytecode;
    buffer.Size = bytecode.BytecodeLength;
    buffer.Encoding = 0;
    if (FAILED(utils->CreateReflection(&buffer, IID_PPV_ARGS(&reflection)))) {
      reflection.Reset();
    }
  }
  if (!reflection) {
    LOG_ERROR << "ShaderReflection: DXIL library reflection failed - all bindings treated as "
                 "used";
    return bindings;
  }
  D3D12_LIBRARY_DESC desc{};
  if (FAILED(reflection->GetDesc(&desc))) {
    LOG_ERROR << "ShaderReflection: DXIL library reflection GetDesc failed";
    return bindings;
  }

  auto fail = [&bindings](const char* method) {
    LOG_ERROR << "ShaderReflection: DXIL library reflection " << method
              << " failed - all bindings treated as used";
    bindings->Bindings.clear();
    return bindings;
  };
  for (unsigned i = 0; i < desc.FunctionCount; ++i) {
    ID3D12FunctionReflection* function = reflection->GetFunctionByIndex(i);
    D3D12_FUNCTION_DESC functionDesc{};
    if (!function || FAILED(function->GetDesc(&functionDesc))) {
      return fail("GetFunctionByIndex");
    }
    UINT64 flags = functionDesc.RequiredFeatureFlags;
    bindings->ResourceHeapIndexing |=
        (flags & D3D_SHADER_REQUIRES_RESOURCE_DESCRIPTOR_HEAP_INDEXING) != 0;
    bindings->SamplerHeapIndexing |=
        (flags & D3D_SHADER_REQUIRES_SAMPLER_DESCRIPTOR_HEAP_INDEXING) != 0;

    for (unsigned j = 0; j < functionDesc.BoundResources; ++j) {
      D3D12_SHADER_INPUT_BIND_DESC bindDesc{};
      if (FAILED(function->GetResourceBindingDesc(j, &bindDesc))) {
        return fail("GetResourceBindingDesc");
      }
      // Functions of a library usually share most of their bindings
      ShaderBinding binding = ToShaderBinding(bindDesc);
      if (std::find(bindings->Bindings.begin(), bindings->Bindings.end(), binding) ==
          bindings->Bindings.end()) {
        bindings->Bindings.push_back(binding);
      }
    }
  }
  bindings->Valid = true;
  return bindings;
}

using ReflectFunction = std::shared_ptr<const ShaderBindings> (*)(const D3D12_SHADER_BYTECODE&);

// Results are cached by bytecode hash, kind separates different reflections of a bytecode
std::shared_ptr<const ShaderBindings> GetCachedBindings(const D3D12_SHADER_BYTECODE& bytecode,
                                                        const char* kind,
                                                        ReflectFunction reflect) {
  if (!bytecode.pShaderBytecode || !bytecode.BytecodeLength) {
    return nullptr;
  }
  static std::mutex mutex;
  static std::unordered_map<std::string, std::shared_ptr<const ShaderBindings>> cache;

  std::string_view data(static_cast<const char*>(bytecode.pShaderBytecode),
                        bytecode.BytecodeLength);
  std::string key = kind + std::to_string(std::hash<std::string_view>{}(data)) + "_" +
                    std::to_string(bytecode.BytecodeLength);

  std::lock_guard<std::mutex> lock(mutex);
  auto it = cache.find(key);
  if (it != cache.end()) {
    return it->second;
  }
  auto bindings = reflect(bytecode);
  cache[key] = bindings;
  return bindings;
}

bool Overlaps(unsigned base0, unsigned count0, unsigned base1, unsigned count1) {
  // count 0 means unbounded
  unsigned long long end0 = count0 ? static_cast<unsigned long long>(base0) + count0 : ULLONG_MAX;
  unsigned long long end1 = count1 ? static_cast<unsigned long long>(base1) + count1 : ULLONG_MAX;
  return base0 < end1 && base1 < end0;
}

bool IsUsedByStage(const ShaderBindings& stage,
                   D3D12_DESCRIPTOR_RANGE_TYPE type,
                   unsigned space,
                   unsigned baseRegister,
                   unsigned numRegisters) {
  if (!stage.Valid) {
    return true;
  }
  for (const ShaderBinding& binding : stage.Bindings) {
    if (binding.Type == type && binding.Space == space &&
        Overlaps(binding.BindPoint, binding.BindCount, baseRegister, numRegisters)) {
      return true;
    }
  }
  return false;
}

class StreamParser : public ID3DX12PipelineParserCallbacks {
public:
  StreamParser(PipelineShaderBindings& bindings) : m_Bindings(bindings) {}
  void VSCb(const D3D12_SHADER_BYTECODE& bytecode) override {
    m_Bindings.SetShader(D3D12_SHADER_VISIBILITY_VERTEX, bytecode);
  }
  void PSCb(const D3D12_SHADER_BYTECODE& bytecode) override {
    m_Bindings.SetShader(D3D12_SHADER_VISIBILITY_PIXEL, bytecode);
  }
  void DSCb(const D3D12_SHADER_BYTECODE& bytecode) override {
    m_Bindings.SetShader(D3D12_SHADER_VISIBILITY_DOMAIN, bytecode);
  }
  void HSCb(const D3D12_SHADER_BYTECODE& bytecode) override {
    m_Bindings.SetShader(D3D12_SHADER_VISIBILITY_HULL, bytecode);
  }
  void GSCb(const D3D12_SHADER_BYTECODE& bytecode) override {
    m_Bindings.SetShader(D3D12_SHADER_VISIBILITY_GEOMETRY, bytecode);
  }
  void ASCb(const D3D12_SHADER_BYTECODE& bytecode) override {
    m_Bindings.SetShader(D3D12_SHADER_VISIBILITY_AMPLIFICATION, bytecode);
  }
  void MSCb(const D3D12_SHADER_BYTECODE& bytecode) override {
    m_Bindings.SetShader(D3D12_SHADER_VISIBILITY_MESH, bytecode);
  }
  void CSCb(const D3D12_SHADER_BYTECODE& bytecode) override {
    m_Bindings.SetComputeShader(bytecode);
  }

private:
  PipelineShaderBindings& m_Bindings;
};

} // namespace

void ReleaseShaderReflection() {
  g_DxcUtils.Reset();
}

std::shared_ptr<const ShaderBindings> ReflectShaderBindings(const D3D12_SHADER_BYTECODE& bytecode) {
  return GetCachedBindings(bytecode, "", Reflect);
}

std::shared_ptr<const ShaderBindings> ReflectLibraryBindings(
    const D3D12_SHADER_BYTECODE& bytecode) {
  return GetCachedBindings(bytecode, "library_", ReflectLibrary);
}

void PipelineShaderBindings::Reset() {
  m_Stages.fill(nullptr);
  m_Compute.reset();
  m_Libraries = false;
  m_Unfiltered = false;
}

void PipelineShaderBindings::SetLibraries(const std::vector<D3D12_SHADER_BYTECODE>& libraries) {
  Reset();
  auto merged = std::make_shared<ShaderBindings>();
  merged->Valid = true;
  for (const D3D12_SHADER_BYTECODE& bytecode : libraries) {
    std::shared_ptr<const ShaderBindings> library = ReflectLibraryBindings(bytecode);
    if (!library || !library->Valid) {
      merged->Valid = false;
      continue;
    }
    merged->ResourceHeapIndexing |= library->ResourceHeapIndexing;
    merged->SamplerHeapIndexing |= library->SamplerHeapIndexing;
    for (const ShaderBinding& binding : library->Bindings) {
      if (std::find(merged->Bindings.begin(), merged->Bindings.end(), binding) ==
          merged->Bindings.end()) {
        merged->Bindings.push_back(binding);
      }
    }
  }
  m_Compute = merged;
  m_Libraries = true;
}

void PipelineShaderBindings::SetComputeShader(const D3D12_SHADER_BYTECODE& bytecode) {
  m_Compute = ReflectShaderBindings(bytecode);
}

bool PipelineShaderBindings::SetComputePipeline(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc) {
  Reset();
  SetComputeShader(desc.CS);
  if (!m_Compute) {
    m_Unfiltered = true;
    return false;
  }
  return true;
}

void PipelineShaderBindings::SetShader(D3D12_SHADER_VISIBILITY stage,
                                       const D3D12_SHADER_BYTECODE& bytecode) {
  if (stage == D3D12_SHADER_VISIBILITY_ALL || stage >= m_Stages.size()) {
    return;
  }
  m_Stages[stage] = ReflectShaderBindings(bytecode);
}

void PipelineShaderBindings::SetGraphicsPipeline(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc) {
  Reset();
  SetShader(D3D12_SHADER_VISIBILITY_VERTEX, desc.VS);
  SetShader(D3D12_SHADER_VISIBILITY_PIXEL, desc.PS);
  SetShader(D3D12_SHADER_VISIBILITY_DOMAIN, desc.DS);
  SetShader(D3D12_SHADER_VISIBILITY_HULL, desc.HS);
  SetShader(D3D12_SHADER_VISIBILITY_GEOMETRY, desc.GS);
}

bool PipelineShaderBindings::SetPipelineStream(const D3D12_PIPELINE_STATE_STREAM_DESC& desc) {
  Reset();
  StreamParser parser(*this);
  if (FAILED(D3DX12ParsePipelineStream(desc, &parser))) {
    LOG_ERROR << "ShaderReflection: Failed to parse pipeline state stream - all bindings "
                 "treated as used";
    Reset();
    m_Unfiltered = true;
    return false;
  }
  // Without any shader there is nothing to filter the bindings by
  if (!m_Compute && std::none_of(m_Stages.begin(), m_Stages.end(),
                                 [](const auto& stage) { return stage != nullptr; })) {
    m_Unfiltered = true;
    return false;
  }
  return true;
}

bool PipelineShaderBindings::IsRangeUsed(D3D12_SHADER_VISIBILITY visibility,
                                         D3D12_DESCRIPTOR_RANGE_TYPE type,
                                         unsigned space,
                                         unsigned baseRegister,
                                         unsigned numRegisters,
                                         bool fromDescriptorTable,
                                         unsigned stages) const {
  if (m_Unfiltered) {
    return true;
  }
  if (numRegisters == UINT_MAX) {
    numRegisters = 0;
  }
  if (m_Compute) {
    return (stages & 1u) && IsUsedByStage(*m_Compute, type, space, baseRegister, numRegisters);
  }
  if (visibility == D3D12_SHADER_VISIBILITY_ALL) {
    for (size_t i = 0; i < m_Stages.size(); ++i) {
      const auto& stage = m_Stages[i];
      if (stage && (stages & (1u << i)) &&
          IsUsedByStage(*stage, type, space, baseRegister, numRegisters)) {
        return true;
      }
    }
    return false;
  }
  if (visibility >= m_Stages.size()) {
    return true;
  }
  const auto& stage = m_Stages[visibility];
  return stage && (stages & (1u << visibility)) &&
         IsUsedByStage(*stage, type, space, baseRegister, numRegisters);
}

bool PipelineShaderBindings::IsAccelerationStructure(D3D12_SHADER_VISIBILITY visibility,
                                                     unsigned space,
                                                     unsigned shaderRegister) const {
  auto declares = [space, shaderRegister](const std::shared_ptr<const ShaderBindings>& stage) {
    if (!stage || !stage->Valid) {
      return false;
    }
    for (const ShaderBinding& binding : stage->Bindings) {
      if (binding.AccelerationStructure && binding.Space == space &&
          Overlaps(binding.BindPoint, binding.BindCount, shaderRegister, 1)) {
        return true;
      }
    }
    return false;
  };
  if (m_Compute) {
    return declares(m_Compute);
  }
  if (visibility == D3D12_SHADER_VISIBILITY_ALL) {
    return std::any_of(m_Stages.begin(), m_Stages.end(), declares);
  }
  return visibility < m_Stages.size() && declares(m_Stages[visibility]);
}

bool PipelineShaderBindings::UsesDirectHeapIndexing(bool sampler) const {
  auto uses = [sampler](const std::shared_ptr<const ShaderBindings>& stage) {
    return stage && stage->Valid &&
           (sampler ? stage->SamplerHeapIndexing : stage->ResourceHeapIndexing);
  };
  if (m_Compute) {
    return uses(m_Compute);
  }
  for (const auto& stage : m_Stages) {
    if (uses(stage)) {
      return true;
    }
  }
  return false;
}

std::string PipelineShaderBindings::GetUnreflectedStages() const {
  // indexed by D3D12_SHADER_VISIBILITY
  static const char* const stageNames[] = {"", "VS", "HS", "DS", "GS", "PS", "AS", "MS"};
  std::string stages;
  auto add = [&stages](const std::shared_ptr<const ShaderBindings>& stage, const char* name) {
    if (stage && !stage->Valid) {
      if (!stages.empty()) {
        stages += ", ";
      }
      stages += name;
    }
  };
  if (m_Compute) {
    add(m_Compute, m_Libraries ? "DXIL libraries" : "CS");
    return stages;
  }
  for (size_t i = 1; i < m_Stages.size() && i < std::size(stageNames); ++i) {
    add(m_Stages[i], stageNames[i]);
  }
  return stages;
}

} // namespace DirectX
} // namespace gits
