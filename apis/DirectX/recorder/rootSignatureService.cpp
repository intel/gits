// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "rootSignatureService.h"
#include "arguments.h"
#include "captureManager.h"

#include <wrl/client.h>
#include <mutex>
#include <shared_mutex>

namespace gits {
namespace DirectX {

void RootSignatureService::SerializeRootSignature(D3D12_ROOT_SIGNATURE_DESC* desc,
                                                  ObjectKey blobKey) {

  RootSignatureInfo* info = new RootSignatureInfo{};
  ParseRootSignatureDesc(*desc, info);

  std::lock_guard<AsymmetricSharedMutex> lock(m_Mutex);
  m_RootSignatureByBlobKey[blobKey] = info;
}

void RootSignatureService::SerializeVersionedRootSignature(
    D3D12_VERSIONED_ROOT_SIGNATURE_DESC* desc, ObjectKey blobKey) {

  RootSignatureInfo* info = new RootSignatureInfo{};

  switch (desc->Version) {
  case D3D_ROOT_SIGNATURE_VERSION_1_0:
    ParseRootSignatureDesc(desc->Desc_1_0, info);
    break;
  case D3D_ROOT_SIGNATURE_VERSION_1_1:
    ParseRootSignatureDesc(desc->Desc_1_1, info);
    break;
  case D3D_ROOT_SIGNATURE_VERSION_1_2:
    ParseRootSignatureDesc(desc->Desc_1_2, info);
    break;
  }

  std::lock_guard<AsymmetricSharedMutex> lock(m_Mutex);
  m_RootSignatureByBlobKey[blobKey] = info;
}

template <typename ROOT_SIGNATURE_DESC>
void RootSignatureService::ParseRootSignatureDesc(ROOT_SIGNATURE_DESC& desc,
                                                  RootSignatureInfo* rootSignatureInfo) {

  for (unsigned paramIndex = 0; paramIndex < desc.NumParameters; ++paramIndex) {
    if (desc.pParameters[paramIndex].ParameterType == D3D12_ROOT_PARAMETER_TYPE_DESCRIPTOR_TABLE) {
      for (unsigned rangeIndex = 0;
           rangeIndex < desc.pParameters[paramIndex].DescriptorTable.NumDescriptorRanges;
           ++rangeIndex) {
        if (desc.pParameters[paramIndex].DescriptorTable.pDescriptorRanges[rangeIndex].RangeType ==
            D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER) {
          rootSignatureInfo->SetDescriptorTableHeapType(paramIndex,
                                                        D3D12_DESCRIPTOR_HEAP_TYPE_SAMPLER);
        } else {
          rootSignatureInfo->SetDescriptorTableHeapType(paramIndex,
                                                        D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV);
        }
      }
    }
  }
}

void RootSignatureService::SetBlobBufferPointer(ObjectKey blobKey, void* blobPointer) {

  // Called for every blob, exclusive locking is expensive
  {
    std::shared_lock<AsymmetricSharedMutex> lock(m_Mutex);
    if (!m_RootSignatureByBlobKey.contains(blobKey)) {
      return;
    }
  }

  std::lock_guard<AsymmetricSharedMutex> lock(m_Mutex);

  auto it = m_RootSignatureByBlobKey.find(blobKey);
  if (it != m_RootSignatureByBlobKey.end()) {
    m_RootSignatureByBlobPointer[blobPointer] = it->second;
    m_RootSignatureByBlobKey.erase(blobKey);
  }
}

void RootSignatureService::CreateRootSignature(void* blobPointer,
                                               unsigned blobLength,
                                               ObjectKey RootSignatureKey) {

  RootSignatureInfo* info{};
  {
    std::shared_lock<AsymmetricSharedMutex> lock(m_Mutex);
    auto it = m_RootSignatureByBlobPointer.find(blobPointer);
    if (it != m_RootSignatureByBlobPointer.end()) {
      info = it->second;
    }
  }

  const bool serialized = info != nullptr;
  if (!serialized) {

    info = new RootSignatureInfo{};

    Microsoft::WRL::ComPtr<ID3D12RootSignatureDeserializer> rootSignatureDeserializer;
    HRESULT res = D3D12CreateRootSignatureDeserializer(blobPointer, blobLength,
                                                       IID_PPV_ARGS(&rootSignatureDeserializer));
    GITS_ASSERT(res == S_OK);

    const D3D12_ROOT_SIGNATURE_DESC* desc = rootSignatureDeserializer->GetRootSignatureDesc();
    ParseRootSignatureDesc(*desc, info);
  }

  std::lock_guard<AsymmetricSharedMutex> lock(m_Mutex);
  if (serialized) {
    m_RootSignatureByBlobPointer.erase(blobPointer);
  }
  m_RootSignatureByRootSignatureKey[RootSignatureKey] = info;
}

void RootSignatureService::SetGraphicsRootSignature(ObjectKey commandListKey,
                                                    ObjectKey RootSignatureKey) {
  SetRootSignature(commandListKey, RootSignatureKey, &CommandListRootSignatures::Graphics);
}

void RootSignatureService::SetComputeRootSignature(ObjectKey commandListKey,
                                                   ObjectKey RootSignatureKey) {
  SetRootSignature(commandListKey, RootSignatureKey, &CommandListRootSignatures::Compute);
}

void RootSignatureService::SetRootSignature(ObjectKey commandListKey,
                                            ObjectKey rootSignatureKey,
                                            RootSignatureMember rootSignature) {
  RootSignatureInfo* info{};
  {
    std::shared_lock<AsymmetricSharedMutex> lock(m_Mutex);
    auto itRootSignature = m_RootSignatureByRootSignatureKey.find(rootSignatureKey);
    GITS_ASSERT(itRootSignature != m_RootSignatureByRootSignatureKey.end());
    info = itRootSignature->second;
    auto it = m_RootSignaturesByCommandListKey.find(commandListKey);
    if (it != m_RootSignaturesByCommandListKey.end()) {
      it->second.*rootSignature = info;
      return;
    }
  }

  std::lock_guard<AsymmetricSharedMutex> lock(m_Mutex);
  m_RootSignaturesByCommandListKey[commandListKey].*rootSignature = info;
}

void RootSignatureService::ResetRootSignatures(ObjectKey commandListKey) {
  std::shared_lock<AsymmetricSharedMutex> lock(m_Mutex);
  auto it = m_RootSignaturesByCommandListKey.find(commandListKey);
  if (it != m_RootSignaturesByCommandListKey.end()) {
    it->second = CommandListRootSignatures{};
  }
}

void RootSignatureService::DestroyCommandList(ObjectKey commandListKey) {
  // Called for every destroyed object, exclusive locking is expensive
  {
    std::shared_lock<AsymmetricSharedMutex> lock(m_Mutex);
    if (!m_RootSignaturesByCommandListKey.contains(commandListKey)) {
      return;
    }
  }

  std::lock_guard<AsymmetricSharedMutex> lock(m_Mutex);
  m_RootSignaturesByCommandListKey.erase(commandListKey);
}

D3D12_DESCRIPTOR_HEAP_TYPE RootSignatureService::GetGraphicsRootSignatureDescriptorHeapType(
    ObjectKey commandListKey, unsigned parameterIndex) {
  return GetDescriptorHeapType(commandListKey, parameterIndex,
                               &CommandListRootSignatures::Graphics);
}

D3D12_DESCRIPTOR_HEAP_TYPE RootSignatureService::GetComputeRootSignatureDescriptorHeapType(
    ObjectKey commandListKey, unsigned parameterIndex) {
  return GetDescriptorHeapType(commandListKey, parameterIndex, &CommandListRootSignatures::Compute);
}

D3D12_DESCRIPTOR_HEAP_TYPE RootSignatureService::GetDescriptorHeapType(
    ObjectKey commandListKey, unsigned parameterIndex, RootSignatureMember rootSignature) {
  std::shared_lock<AsymmetricSharedMutex> lock(m_Mutex);
  D3D12_DESCRIPTOR_HEAP_TYPE type{};
  auto it = m_RootSignaturesByCommandListKey.find(commandListKey);
  if (it != m_RootSignaturesByCommandListKey.end() && it->second.*rootSignature) {
    type = (it->second.*rootSignature)->GetDescriptorTableHeapType(parameterIndex);
  }
  return type;
}

} // namespace DirectX
} // namespace gits
