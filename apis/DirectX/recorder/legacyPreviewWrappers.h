// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "wrappersAuto.h"
#include "legacyPreviewInterfaces.h"

namespace gits {
namespace DirectX {

// Virtual methods must stay in the declaration order of the legacy ID3D12GraphicsCommandListPreview
// interface, the application calls them through its vtable. BaseWrapperT must wrap the interface
// the legacy preview interface derives from.
template <typename InterfaceT, typename BaseWrapperT>
class LegacyGraphicsCommandListPreviewWrapper : public BaseWrapperT {
public:
  LegacyGraphicsCommandListPreviewWrapper(REFIID riid, IUnknown* object)
      : BaseWrapperT(riid, object) {
    this->InsertIID(__uuidof(InterfaceT));
  }

  virtual void SetWorkGraphMaximumGPUInputRecords(UINT MaxRecords, UINT MaxNodeInputs);

  virtual void ConvertLinearAlgebraMatrix(const D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_INFO* pDesc,
                                          UINT DescCount);
};

using ID3D12GraphicsCommandListPreviewSdk717Wrapper =
    LegacyGraphicsCommandListPreviewWrapper<ID3D12GraphicsCommandListPreviewSdk717,
                                            ID3D12GraphicsCommandList10Wrapper>;

using ID3D12GraphicsCommandListPreviewSdk720Wrapper =
    LegacyGraphicsCommandListPreviewWrapper<ID3D12GraphicsCommandListPreviewSdk720,
                                            ID3D12GraphicsCommandList11Wrapper>;

class ID3D12DevicePreviewSdk717Wrapper : public IUnknownWrapper {
public:
  ID3D12DevicePreviewSdk717Wrapper(REFIID riid, IUnknown* object) : IUnknownWrapper(riid, object) {
    InsertIID(__uuidof(ID3D12DevicePreviewSdk717));
  }

  virtual void GetLinearAlgebraMatrixConversionDestinationInfo(
      D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DEST_INFO* pDesc);
};

// Calls are recorded as the ID3D12GraphicsCommandListPreview and ID3D12DevicePreview commands, the
// player picks the interface the replay runtime implements.
class ID3D12GraphicsCommandList13Sdk621Wrapper : public ID3D12GraphicsCommandList12Wrapper {
public:
  ID3D12GraphicsCommandList13Sdk621Wrapper(REFIID riid, IUnknown* object)
      : ID3D12GraphicsCommandList12Wrapper(riid, object) {
    InsertIID(__uuidof(ID3D12GraphicsCommandList13Sdk621));
  }

  virtual void ConvertLinearAlgebraMatrix(const D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_INFO* pDesc,
                                          UINT DescCount);
};

class ID3D12Device17Sdk621Wrapper : public ID3D12Device16Wrapper {
public:
  ID3D12Device17Sdk621Wrapper(REFIID riid, IUnknown* object) : ID3D12Device16Wrapper(riid, object) {
    InsertIID(__uuidof(ID3D12Device17Sdk621));
  }

  virtual void GetLinearAlgebraMatrixConversionDestinationInfo(
      D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DEST_INFO* pDesc);

  virtual HRESULT SetDefaultPrecompiledShaderCacheSession(
      ID3D12ShaderCacheSession1* pSession, D3D12_SHADER_CACHE_SESSION_SUBOBJECT_FLAGS Flags);
};

// Wrap the object if riid identifies a legacy preview interface or an interface missing from the
// Agility SDK GITS is built with. Legacy preview interfaces may share their IID with current ones,
// the object then decides which layout it has. Must be checked before the regular wrapper
// creators. Return false if riid identifies none of these interfaces.
bool WrapLegacyPreview(REFIID riid, void** object);
bool WrapLegacyPreviewNoStore(REFIID riid, void** object);

} // namespace DirectX
} // namespace gits
