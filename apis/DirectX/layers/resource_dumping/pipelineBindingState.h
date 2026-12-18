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
#include "shaderAccessInstrumentation.h"

#include <d3d12.h>
#include <fstream>
#include <string>
#include <unordered_map>
#include <array>
#include <vector>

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
  // Descriptor handles and buffer locations are the ones the commands are replayed with
  void SetDescriptorTable(unsigned parameterIndex,
                          ObjectKey descriptorHeapKey,
                          unsigned descriptorHeapIndex,
                          D3D12_GPU_DESCRIPTOR_HANDLE baseDescriptor);
  void SetConstant(unsigned parameterIndex, unsigned data, unsigned offset);
  void SetConstants(unsigned parameterIndex, unsigned* data, unsigned offset, unsigned size);
  void SetConstantBufferView(unsigned parameterIndex,
                             ObjectKey resourceKey,
                             unsigned resourceOffset,
                             D3D12_GPU_VIRTUAL_ADDRESS bufferLocation);
  void SetUnorderedAccessView(unsigned parameterIndex,
                              ObjectKey resourceKey,
                              unsigned resourceOffset,
                              D3D12_GPU_VIRTUAL_ADDRESS bufferLocation);
  void SetShaderResourceView(unsigned parameterIndex,
                             ObjectKey resourceKey,
                             unsigned resourceOffset,
                             D3D12_GPU_VIRTUAL_ADDRESS bufferLocation);
  // Sets the root arguments again, they are lost once another root signature is set
  void Apply(ID3D12GraphicsCommandList* commandList, bool compute) const;
  // Tells if the arguments of ExecuteIndirect set root arguments, which ties the command
  // signature to a root signature
  static bool SetsRootArguments(const D3D12_COMMAND_SIGNATURE_DESC& commandSignature);
  // Resets the root arguments a command signature sets, as ExecuteIndirect does once it is
  // done: root constants are zeroed and root descriptors are unset
  void ResetIndirectArguments(const D3D12_COMMAND_SIGNATURE_DESC& commandSignature);
  // Returns false if no descriptor table is set for the root parameter
  bool GetDescriptorTable(unsigned parameterIndex,
                          ObjectKey& descriptorHeapKey,
                          unsigned& descriptorHeapIndex) const;
  // Offset of the range from the start of the descriptor table
  static unsigned GetRangeOffset(const D3D12_ROOT_PARAMETER1& rootParameter, unsigned rangeIndex);
  // usedBindings - if set only bindings referenced by shaders are dumped
  // accesses - if available only descriptors accessed by shaders are dumped
  // commandSignature - set for ExecuteIndirect, whose arguments can set root arguments
  void DumpState(std::ofstream& stream,
                 const PipelineShaderBindings* usedBindings = nullptr,
                 const ShaderAccesses* accesses = nullptr,
                 const D3D12_COMMAND_SIGNATURE_DESC* commandSignature = nullptr);
  // Dumps descriptors of a descriptor table bound at descriptorHeapIndex
  // anyShaderRecord - the descriptor table is a local root argument, accesses through which are
  // recorded for all the shader records together
  void DumpDescriptorTable(std::ofstream& stream,
                           const D3D12_ROOT_PARAMETER1& rootParameter,
                           ObjectKey descriptorHeapKey,
                           unsigned descriptorHeapIndex,
                           const PipelineShaderBindings* usedBindings,
                           const std::string& indent,
                           const ShaderAccesses* accesses = nullptr,
                           bool anyShaderRecord = false);
  static bool IsParameterUsed(const D3D12_ROOT_PARAMETER1& rootParameter,
                              const PipelineShaderBindings& usedBindings);
  // true if the root SRV is declared by shaders as an acceleration structure
  static bool IsAccelerationStructure(const D3D12_ROOT_PARAMETER1& rootParameter,
                                      const PipelineShaderBindings* usedBindings);
  std::vector<UavView> GetUAVs(const PipelineShaderBindings* usedBindings);

private:
  // annotation - appended to the line of the descriptor
  void DumpDescriptor(std::ofstream& stream,
                      ObjectKey descriptorHeapKey,
                      unsigned descriptorHeapIndex,
                      bool sampler,
                      const std::string& indent,
                      const std::string& annotation);
  void DumpHeapAccesses(std::ofstream& stream, const ShaderAccesses& accesses, bool sampler);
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
    // Values the binding is replayed with
    D3D12_GPU_DESCRIPTOR_HANDLE BaseDescriptor{};
    D3D12_GPU_VIRTUAL_ADDRESS BufferLocation{};
    std::vector<unsigned> Constants;
    std::vector<bool> ConstantsSet;
  };
  void SetConstantValues(Binding& binding, const unsigned* data, unsigned offset, unsigned size);

  std::unordered_map<unsigned, Binding> m_Bindings;
};

} // namespace DirectX
} // namespace gits
