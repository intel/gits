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

// Wrap the object if riid identifies a legacy preview interface. Legacy preview interfaces may
// share their IID with current ones, the object then decides which layout it has. Must be checked
// before the regular wrapper creators. Return false if the object does not have a legacy preview
// interface.
bool WrapLegacyPreview(REFIID riid, void** object);
bool WrapLegacyPreviewNoStore(REFIID riid, void** object);

} // namespace DirectX
} // namespace gits
