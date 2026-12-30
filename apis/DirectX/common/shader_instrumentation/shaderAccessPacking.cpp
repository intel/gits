// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "shaderAccessPacking.h"
#include "resourceStateEnhanced.h"

#include <algorithm>
#include <sstream>
#include <vector>

namespace gits {
namespace DirectX {

namespace {

constexpr unsigned ThreadsPerGroup = 64;
// The thread groups are dispatched in rows, as a dimension of a dispatch is limited
constexpr unsigned MaxGroupsPerRow = 1024;

enum RootParameter : unsigned {
  BufferParameter,
  PackedBufferParameter,
  LayoutParameter,
  RootParameterCount
};

// A thread packs the values kept in one 32-bit value of the packed content
const char* const PackShader = R"(
ByteAddressBuffer g_Buffer : register(t0);
RWByteAddressBuffer g_PackedBuffer : register(u0);

cbuffer Layout : register(b0)
{
  // Numbers of the values of the slots and of the values of the records, which follow them
  uint g_SlotValues;
  uint g_RecordValues;
  // Threads in a row of the dispatch
  uint g_RowSize;
};

static const uint PackedSlotValues = 32 / SLOT_VALUE_BITS;
static const uint PackedRecordValues = 32 / RECORD_VALUE_BITS;

[numthreads(THREADS_PER_GROUP, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
  const uint packedSlots = (g_SlotValues + PackedSlotValues - 1) / PackedSlotValues;
  const uint packedRecords = (g_RecordValues + PackedRecordValues - 1) / PackedRecordValues;
  const uint index = id.y * g_RowSize + id.x;
  if (index >= packedSlots + packedRecords) {
    return;
  }
  uint packed = 0;
  uint i;
  if (index < packedSlots) {
    const uint first = index * PackedSlotValues;
    const uint count = min(PackedSlotValues, g_SlotValues - first);
    for (i = 0; i < count; ++i) {
      if (g_Buffer.Load((first + i) * 4) != 0) {
        packed |= 1u << (i * SLOT_VALUE_BITS);
      }
    }
  } else {
    const uint first = (index - packedSlots) * PackedRecordValues;
    const uint count = min(PackedRecordValues, g_RecordValues - first);
    for (i = 0; i < count; ++i) {
      const uint value = g_Buffer.Load((g_SlotValues + first + i) * 4);
      if (value != 0) {
        const uint use = (value >> RECORD_USE_SHIFT) & RECORD_USE_MASK;
        packed |= (1u | (use << 1)) << (i * RECORD_VALUE_BITS);
      }
    }
  }
  g_PackedBuffer.Store(index * 4, packed);
}
)";

std::string HrToString(HRESULT hr) {
  std::ostringstream stream;
  stream << "0x" << std::hex << static_cast<unsigned>(hr);
  return stream.str();
}

std::string GetPackShader() {
  std::ostringstream source;
  source << "#define THREADS_PER_GROUP " << ThreadsPerGroup << "\n"
         << "#define SLOT_VALUE_BITS " << ShaderAccessPackedSlotValueBits << "\n"
         << "#define RECORD_VALUE_BITS " << ShaderAccessPackedRecordValueBits << "\n"
         << "#define RECORD_USE_SHIFT " << ShaderAccessRecordUseShift << "\n"
         << "#define RECORD_USE_MASK " << ShaderAccessRecordUseMask << "\n"
         << PackShader;
  return source.str();
}

} // namespace

bool ShaderAccessPacking::Initialize(ID3D12Device* device, std::string& error) {
  if (!m_Initialized) {
    m_Initialized = true;

    D3D12_ROOT_PARAMETER parameters[RootParameterCount]{};
    parameters[BufferParameter].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[PackedBufferParameter].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[LayoutParameter].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[LayoutParameter].Constants.Num32BitValues = 3;
    D3D12_ROOT_SIGNATURE_DESC rootSignatureDesc{};
    rootSignatureDesc.NumParameters = RootParameterCount;
    rootSignatureDesc.pParameters = parameters;

    Microsoft::WRL::ComPtr<ID3DBlob> blob;
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    std::vector<uint8_t> bytecode;
    HRESULT hr = D3D12SerializeRootSignature(&rootSignatureDesc, D3D_ROOT_SIGNATURE_VERSION_1,
                                             &blob, &errors);
    if (SUCCEEDED(hr)) {
      hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                       IID_PPV_ARGS(&m_RootSignature));
    }
    if (FAILED(hr)) {
      m_Error = "creation of the root signature for packing the accesses failed " + HrToString(hr);
    } else if (CompileInstrumentationShader(GetPackShader(), bytecode, m_Error)) {
      D3D12_COMPUTE_PIPELINE_STATE_DESC pipelineStateDesc{};
      pipelineStateDesc.pRootSignature = m_RootSignature.Get();
      pipelineStateDesc.CS.pShaderBytecode = bytecode.data();
      pipelineStateDesc.CS.BytecodeLength = bytecode.size();
      hr = device->CreateComputePipelineState(&pipelineStateDesc, IID_PPV_ARGS(&m_PipelineState));
      if (FAILED(hr)) {
        m_PipelineState.Reset();
        m_Error =
            "creation of the pipeline state for packing the accesses failed " + HrToString(hr);
      }
    }
  }
  error = m_Error;
  return m_Error.empty();
}

void ShaderAccessPacking::Pack(ID3D12GraphicsCommandList* commandList,
                               ID3D12Resource* buffer,
                               ID3D12Resource* packedBuffer,
                               const ShaderAccesses& accesses) const {
  const unsigned slotValues = accesses.SlotsSize / sizeof(uint32_t);
  const unsigned recordValues = (accesses.BufferSize - accesses.SlotsSize) / sizeof(uint32_t);
  const unsigned threads = accesses.GetPackedSize() / sizeof(uint32_t);
  const unsigned groups = (threads + ThreadsPerGroup - 1) / ThreadsPerGroup;
  const unsigned groupsPerRow = std::min(groups, MaxGroupsPerRow);
  const unsigned rows = (groups + groupsPerRow - 1) / groupsPerRow;
  const UINT layout[] = {slotValues, recordValues, groupsPerRow * ThreadsPerGroup};

  // What the instrumented command recorded is there once the buffer is a shader resource
  ResourceStateEnhanced state(commandList, buffer,
                              BarrierState(D3D12_RESOURCE_STATE_UNORDERED_ACCESS));
  state.SetState(D3D12_RESOURCE_STATE_NON_PIXEL_SHADER_RESOURCE);
  commandList->SetComputeRootSignature(m_RootSignature.Get());
  commandList->SetPipelineState(m_PipelineState.Get());
  commandList->SetComputeRootShaderResourceView(BufferParameter, buffer->GetGPUVirtualAddress());
  commandList->SetComputeRootUnorderedAccessView(PackedBufferParameter,
                                                 packedBuffer->GetGPUVirtualAddress());
  commandList->SetComputeRoot32BitConstants(LayoutParameter, static_cast<UINT>(std::size(layout)),
                                            layout, 0);
  commandList->Dispatch(groupsPerRow, rows, 1);
  state.RevertState();
}

} // namespace DirectX
} // namespace gits
