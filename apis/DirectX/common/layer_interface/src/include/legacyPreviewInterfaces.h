// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "directx.h"

namespace gits {
namespace DirectX {

// Preview interfaces as declared by Agility SDK 1.717 preview. Applications built against that SDK
// use these IIDs and vtable layouts, which differ from the preview interfaces of the same name in
// the Agility SDK GITS is built with.

struct DECLSPEC_UUID("536d9bb6-9eee-4c75-86e8-e29e29e08ed3")
    DECLSPEC_NOVTABLE ID3D12GraphicsCommandListPreviewSdk717 : public ID3D12GraphicsCommandList10 {
public:
  virtual void STDMETHODCALLTYPE SetWorkGraphMaximumGPUInputRecords(UINT MaxRecords,
                                                                    UINT MaxNodeInputs) = 0;

  virtual void STDMETHODCALLTYPE ConvertLinearAlgebraMatrix(
      const D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_INFO* pDesc, UINT DescCount) = 0;
};

struct DECLSPEC_UUID("55ea41d3-6bf5-4332-bbf9-905e6b4e2930")
    DECLSPEC_NOVTABLE ID3D12DevicePreviewSdk717 : public IUnknown {
public:
  virtual void STDMETHODCALLTYPE GetLinearAlgebraMatrixConversionDestinationInfo(
      D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DEST_INFO* pDesc) = 0;
};

// ID3D12GraphicsCommandListPreview as declared by Agility SDK 1.720 and 1.721 preview. It has the
// IID of ID3D12GraphicsCommandListPreview in the Agility SDK GITS is built with, but derives from
// ID3D12GraphicsCommandList11 instead of ID3D12GraphicsCommandList12. The IID alone does not tell
// the layouts apart, see IsGraphicsCommandListPreviewSdk720.

struct DECLSPEC_UUID("447e915c-c6f9-47e8-84d9-dc4f4495d230")
    DECLSPEC_NOVTABLE ID3D12GraphicsCommandListPreviewSdk720 : public ID3D12GraphicsCommandList11 {
public:
  virtual void STDMETHODCALLTYPE SetWorkGraphMaximumGPUInputRecords(UINT MaxRecords,
                                                                    UINT MaxNodeInputs) = 0;

  virtual void STDMETHODCALLTYPE ConvertLinearAlgebraMatrix(
      const D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_INFO* pDesc, UINT DescCount) = 0;
};

// Interfaces declared by Agility SDK 1.621 but not by the Agility SDK GITS is built with. They
// promote the linear algebra preview methods, ConvertLinearAlgebraMatrix directly follows the
// ID3D12GraphicsCommandList12 methods, unlike in ID3D12GraphicsCommandListPreview.

struct DECLSPEC_UUID("6d12206e-d404-44f7-9d86-5495f87c6f3f")
    DECLSPEC_NOVTABLE ID3D12GraphicsCommandList13Sdk621 : public ID3D12GraphicsCommandList12 {
public:
  virtual void STDMETHODCALLTYPE ConvertLinearAlgebraMatrix(
      const D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_INFO* pDesc, UINT DescCount) = 0;
};

struct DECLSPEC_UUID("42f64b44-6264-4a04-b644-34ff8d280c1a") DECLSPEC_NOVTABLE ID3D12Device17Sdk621
    : public ID3D12Device16 {
public:
  virtual void STDMETHODCALLTYPE GetLinearAlgebraMatrixConversionDestinationInfo(
      D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DEST_INFO* pDesc) = 0;

  virtual HRESULT STDMETHODCALLTYPE SetDefaultPrecompiledShaderCacheSession(
      ID3D12ShaderCacheSession1* pSession, D3D12_SHADER_CACHE_SESSION_SUBOBJECT_FLAGS Flags) = 0;
};

// Return true if commandList, which implements ID3D12GraphicsCommandListPreview, has the Agility SDK
// 1.720 and 1.721 preview layout. Those SDKs do not declare ID3D12GraphicsCommandList12, the later
// layout derives from it. The runtime that owns the command list decides, a process may load
// several Agility SDK runtimes through ID3D12DeviceFactory.
inline bool IsGraphicsCommandListPreviewSdk720(IUnknown* commandList) {
  ID3D12GraphicsCommandList12* commandList12{};
  if (FAILED(commandList->QueryInterface(IID_PPV_ARGS(&commandList12)))) {
    return true;
  }
  commandList12->Release();
  return false;
}

// The recorder wraps objects queried for these interfaces separately, the wrapper may get its own
// object key.
inline bool IsLegacyPreview(REFIID riid) {
  return riid == __uuidof(ID3D12GraphicsCommandListPreviewSdk717) ||
         riid == __uuidof(ID3D12GraphicsCommandListPreviewSdk720) ||
         riid == __uuidof(ID3D12DevicePreviewSdk717) ||
         riid == __uuidof(ID3D12GraphicsCommandList13Sdk621) ||
         riid == __uuidof(ID3D12Device17Sdk621);
}

} // namespace DirectX
} // namespace gits
