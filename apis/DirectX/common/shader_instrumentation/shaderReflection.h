// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <d3d12.h>
#include <array>
#include <memory>
#include <string>
#include <vector>

namespace gits {
namespace DirectX {

struct ShaderBinding {
  D3D12_DESCRIPTOR_RANGE_TYPE Type{};
  unsigned Space{};
  unsigned BindPoint{};
  // 0 means unbounded
  unsigned BindCount{};
  // SRV declared as RaytracingAccelerationStructure
  bool AccelerationStructure{};

  bool operator==(const ShaderBinding&) const = default;
};

struct ShaderBindings {
  // false if reflection failed - all bindings are treated as used
  bool Valid{};
  // SM6.6 ResourceDescriptorHeap / SamplerDescriptorHeap access
  bool ResourceHeapIndexing{};
  bool SamplerHeapIndexing{};
  std::vector<ShaderBinding> Bindings;
};

// Results are cached by bytecode hash
std::shared_ptr<const ShaderBindings> ReflectShaderBindings(const D3D12_SHADER_BYTECODE& bytecode);
// Bindings of all the functions of a DXIL library
std::shared_ptr<const ShaderBindings> ReflectLibraryBindings(const D3D12_SHADER_BYTECODE& bytecode);

void ReleaseShaderReflection();

class PipelineShaderBindings {
public:
  void Reset();
  void SetShader(D3D12_SHADER_VISIBILITY stage, const D3D12_SHADER_BYTECODE& bytecode);
  void SetGraphicsPipeline(const D3D12_GRAPHICS_PIPELINE_STATE_DESC& desc);
  // returns false if the pipeline has no compute shader - all bindings are then treated as used
  bool SetComputePipeline(const D3D12_COMPUTE_PIPELINE_STATE_DESC& desc);
  void SetComputeShader(const D3D12_SHADER_BYTECODE& bytecode);
  // returns false if parsing failed or the stream has no shader - all bindings are then treated
  // as used
  bool SetPipelineStream(const D3D12_PIPELINE_STATE_STREAM_DESC& desc);
  // DXIL libraries of a raytracing state object - bindings of all their functions are used
  void SetLibraries(const std::vector<D3D12_SHADER_BYTECODE>& libraries);

  // stages - bit per stage to check, indexed by D3D12_SHADER_VISIBILITY (bit 0 is the compute
  // shader or the DXIL libraries)
  bool IsRangeUsed(D3D12_SHADER_VISIBILITY visibility,
                   D3D12_DESCRIPTOR_RANGE_TYPE type,
                   unsigned space,
                   unsigned baseRegister,
                   unsigned numRegisters,
                   bool fromDescriptorTable,
                   unsigned stages = UINT_MAX) const;
  // SM6.6 ResourceDescriptorHeap / SamplerDescriptorHeap access - used descriptors are unknown
  bool UsesDirectHeapIndexing(bool sampler) const;
  // stages with failed reflection - all bindings visible to them are treated as used
  std::string GetUnreflectedStages() const;
  bool IsUsed(D3D12_SHADER_VISIBILITY visibility,
              D3D12_DESCRIPTOR_RANGE_TYPE type,
              unsigned space,
              unsigned shaderRegister,
              bool fromDescriptorTable,
              unsigned stages = UINT_MAX) const {
    return IsRangeUsed(visibility, type, space, shaderRegister, 1, fromDescriptorTable, stages);
  }
  // true if a reflected shader declares a RaytracingAccelerationStructure at the SRV register
  bool IsAccelerationStructure(D3D12_SHADER_VISIBILITY visibility,
                               unsigned space,
                               unsigned shaderRegister) const;

private:
  // indexed by D3D12_SHADER_VISIBILITY (VERTEX..MESH)
  std::array<std::shared_ptr<const ShaderBindings>, D3D12_SHADER_VISIBILITY_MESH + 1> m_Stages{};
  // compute and raytracing ignore root parameter visibility
  std::shared_ptr<const ShaderBindings> m_Compute;
  // set if m_Compute holds bindings of DXIL libraries
  bool m_Libraries{};
  // set if pipeline shaders are unknown - no filtering is applied
  bool m_Unfiltered{};
};

} // namespace DirectX
} // namespace gits
