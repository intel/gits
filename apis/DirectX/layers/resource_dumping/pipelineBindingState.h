// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once
#include "arguments.h"

#include "descriptorHeapTracker.h"
#include "shaderReflection.h"

#include <d3d12.h>
#include <fstream>
#include <unordered_map>
#include <array>

namespace gits {
namespace DirectX {

struct UavView {
  ObjectKey ResourceKey{};
  bool HasDesc{};
  unsigned MipSlice{};
  unsigned FirstArraySlice{};
  unsigned ArraySize{UINT_MAX};
  unsigned PlaneSlice{};

  bool operator==(const UavView&) const = default;
};

class PipelineBindingState {
public:
  PipelineBindingState(DescriptorHeapTracker& descriptorService)
      : m_DescriptorService(descriptorService) {}
  void Reset();
  void SetRootSignature(D3D12_ROOT_SIGNATURE_DESC2* desc);
  void SetDescriptorTable(unsigned parameterIndex,
                          ObjectKey descriptorHeapKey,
                          unsigned descriptorHeapIndex);
  void SetConstant(unsigned parameterIndex, unsigned data, unsigned offset);
  void SetConstants(unsigned parameterIndex, unsigned* data, unsigned offset, unsigned size);
  void SetConstantBufferView(unsigned parameterIndex,
                             ObjectKey resourceKey,
                             unsigned resourceOffset);
  void SetUnorderedAccessView(unsigned parameterIndex,
                              ObjectKey resourceKey,
                              unsigned resourceOffset);
  void SetShaderResourceView(unsigned parameterIndex,
                             ObjectKey resourceKey,
                             unsigned resourceOffset);
  // usedBindings - if set only bindings referenced by shaders are dumped
  void DumpState(std::ofstream& stream, const PipelineShaderBindings* usedBindings = nullptr);
  std::vector<UavView> GetUAVs(const PipelineShaderBindings* usedBindings);

private:
  void DumpShaderResourceView(std::ofstream& stream, const D3D12_SHADER_RESOURCE_VIEW_DESC& desc);
  void DumpUnorderedAccessView(std::ofstream& stream, const D3D12_UNORDERED_ACCESS_VIEW_DESC& desc);
  void DumpSampler(std::ofstream& stream, const D3D12_SAMPLER_DESC& desc);

private:
  DescriptorHeapTracker& m_DescriptorService;
  D3D12_ROOT_SIGNATURE_DESC2* m_RootSignatureDesc{};

  struct Binding {
    D3D12_ROOT_PARAMETER_TYPE Type{};
    union {
      struct {
        ObjectKey DescriptorHeapKey;
        unsigned DescriptorHeapIndex;
      } DescriptorTable{};
      struct {
        ObjectKey ResourceKey;
        unsigned ResourceOffset;
      } Descriptor;
      struct {
      } Constant;
    };
  };
  std::unordered_map<unsigned, Binding> m_Bindings;
};

} // namespace DirectX
} // namespace gits
