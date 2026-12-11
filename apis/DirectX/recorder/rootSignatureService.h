// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once
#include "arguments.h"

#include "iunknownWrapper.h"
#include "log.h"
#include "asymmetricSharedMutex.h"

#include <unordered_map>
#include <d3d12.h>

namespace gits {
namespace DirectX {

class RootSignatureService {
public:
  void SerializeRootSignature(D3D12_ROOT_SIGNATURE_DESC* desc, ObjectKey blobKey);
  void SerializeVersionedRootSignature(D3D12_VERSIONED_ROOT_SIGNATURE_DESC* desc,
                                       ObjectKey blobKey);
  void SetBlobBufferPointer(ObjectKey blobKey, void* blobPointer);
  void CreateRootSignature(void* blobPointer, unsigned blobLength, ObjectKey rootSignatureKey);

  void SetGraphicsRootSignature(ObjectKey commandListKey, ObjectKey rootSignatureKey);
  void SetComputeRootSignature(ObjectKey commandListKey, ObjectKey rootSignatureKey);
  void ResetRootSignatures(ObjectKey commandListKey);
  void DestroyCommandList(ObjectKey commandListKey);
  D3D12_DESCRIPTOR_HEAP_TYPE GetGraphicsRootSignatureDescriptorHeapType(ObjectKey commandListKey,
                                                                        unsigned parameterIndex);
  D3D12_DESCRIPTOR_HEAP_TYPE GetComputeRootSignatureDescriptorHeapType(ObjectKey commandListKey,
                                                                       unsigned parameterIndex);

private:
  class RootSignatureInfo {
  public:
    void SetDescriptorTableHeapType(unsigned parameterIndex, D3D12_DESCRIPTOR_HEAP_TYPE type) {
      m_DescriptorTableHeapTypeByParameterIndex[parameterIndex] = type;
    }
    D3D12_DESCRIPTOR_HEAP_TYPE GetDescriptorTableHeapType(unsigned parameterIndex) {
      auto it = m_DescriptorTableHeapTypeByParameterIndex.find(parameterIndex);
      GITS_ASSERT(it != m_DescriptorTableHeapTypeByParameterIndex.end());
      return it->second;
    }

  private:
    std::unordered_map<unsigned, D3D12_DESCRIPTOR_HEAP_TYPE>
        m_DescriptorTableHeapTypeByParameterIndex;
  };

  // A command list is recorded by one thread at a time, so its entry is modified under shared lock
  struct CommandListRootSignatures {
    RootSignatureInfo* Graphics{};
    RootSignatureInfo* Compute{};
  };
  using RootSignatureMember = RootSignatureInfo* CommandListRootSignatures::*;

private:
  template <typename ROOT_SIGNATURE_DESC>
  void ParseRootSignatureDesc(ROOT_SIGNATURE_DESC& desc, RootSignatureInfo* rootSignatureInfo);
  void SetRootSignature(ObjectKey commandListKey,
                        ObjectKey rootSignatureKey,
                        RootSignatureMember rootSignature);
  D3D12_DESCRIPTOR_HEAP_TYPE GetDescriptorHeapType(ObjectKey commandListKey,
                                                   unsigned parameterIndex,
                                                   RootSignatureMember rootSignature);

private:
  std::unordered_map<ObjectKey, RootSignatureInfo*> m_RootSignatureByBlobKey;
  std::unordered_map<void*, RootSignatureInfo*> m_RootSignatureByBlobPointer;
  std::unordered_map<ObjectKey, RootSignatureInfo*> m_RootSignatureByRootSignatureKey;

  std::unordered_map<ObjectKey, CommandListRootSignatures> m_RootSignaturesByCommandListKey;

  AsymmetricSharedMutex m_Mutex;
};

} // namespace DirectX
} // namespace gits
