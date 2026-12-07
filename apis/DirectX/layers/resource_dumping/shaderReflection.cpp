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
      LOG_ERROR << "PipelineStateDump: Failed to create DXC utils instance";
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

std::shared_ptr<const ShaderBindings> Reflect(const D3D12_SHADER_BYTECODE& bytecode) {
  auto bindings = std::make_shared<ShaderBindings>();
  Microsoft::WRL::ComPtr<ID3D12ShaderReflection> reflection = CreateReflection(bytecode);
  if (!reflection) {
    LOG_ERROR << "PipelineStateDump: Shader reflection failed - all bindings treated as used";
    return bindings;
  }
  D3D12_SHADER_DESC desc{};
  if (FAILED(reflection->GetDesc(&desc))) {
    LOG_ERROR << "PipelineStateDump: Shader reflection GetDesc failed";
    return bindings;
  }
  UINT64 flags = reflection->GetRequiresFlags();
  bindings->ResourceHeapIndexing = flags & D3D_SHADER_REQUIRES_RESOURCE_DESCRIPTOR_HEAP_INDEXING;
  bindings->SamplerHeapIndexing = flags & D3D_SHADER_REQUIRES_SAMPLER_DESCRIPTOR_HEAP_INDEXING;

  for (unsigned i = 0; i < desc.BoundResources; ++i) {
    D3D12_SHADER_INPUT_BIND_DESC bindDesc{};
    if (FAILED(reflection->GetResourceBindingDesc(i, &bindDesc))) {
      LOG_ERROR << "PipelineStateDump: Shader reflection GetResourceBindingDesc failed - all "
                   "bindings treated as used";
      bindings->Bindings.clear();
      return bindings;
    }
    ShaderBinding binding{};
    binding.Type = ToRangeType(bindDesc.Type);
    binding.Space = bindDesc.Space;
    binding.BindPoint = bindDesc.BindPoint;
    binding.BindCount = bindDesc.BindCount == UINT_MAX ? 0 : bindDesc.BindCount;
    bindings->Bindings.push_back(binding);
  }
  bindings->Valid = true;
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
  if (!bytecode.pShaderBytecode || !bytecode.BytecodeLength) {
    return nullptr;
  }
  static std::mutex mutex;
  static std::unordered_map<std::string, std::shared_ptr<const ShaderBindings>> cache;

  std::string_view data(static_cast<const char*>(bytecode.pShaderBytecode),
                        bytecode.BytecodeLength);
  std::string key = std::to_string(std::hash<std::string_view>{}(data)) + "_" +
                    std::to_string(bytecode.BytecodeLength);

  std::lock_guard<std::mutex> lock(mutex);
  auto it = cache.find(key);
  if (it != cache.end()) {
    return it->second;
  }
  auto bindings = Reflect(bytecode);
  cache[key] = bindings;
  return bindings;
}

void PipelineShaderBindings::Reset() {
  m_Stages.fill(nullptr);
  m_Compute.reset();
  m_Unfiltered = false;
}

void PipelineShaderBindings::SetComputeShader(const D3D12_SHADER_BYTECODE& bytecode) {
  m_Compute = ReflectShaderBindings(bytecode);
}

void PipelineShaderBindings::SetComputePipeline(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc) {
  Reset();
  SetComputeShader(desc.CS);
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
    LOG_ERROR << "PipelineStateDump: Failed to parse pipeline state stream - all bindings "
                 "treated as used";
    Reset();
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
                                         bool fromDescriptorTable) const {
  if (m_Unfiltered) {
    return true;
  }
  if (numRegisters == UINT_MAX) {
    numRegisters = 0;
  }
  if (m_Compute) {
    return IsUsedByStage(*m_Compute, type, space, baseRegister, numRegisters);
  }
  if (visibility == D3D12_SHADER_VISIBILITY_ALL) {
    for (const auto& stage : m_Stages) {
      if (stage && IsUsedByStage(*stage, type, space, baseRegister, numRegisters)) {
        return true;
      }
    }
    return false;
  }
  if (visibility >= m_Stages.size()) {
    return true;
  }
  const auto& stage = m_Stages[visibility];
  return stage && IsUsedByStage(*stage, type, space, baseRegister, numRegisters);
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
    add(m_Compute, "CS");
    return stages;
  }
  for (size_t i = 1; i < m_Stages.size() && i < std::size(stageNames); ++i) {
    add(m_Stages[i], stageNames[i]);
  }
  return stages;
}

} // namespace DirectX
} // namespace gits
