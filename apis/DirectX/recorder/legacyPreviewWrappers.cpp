// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "legacyPreviewWrappers.h"
#include "captureManager.h"
#include "interfaceArgumentUpdaters.h"
#include "commandsAuto.h"
#include "commandsCustom.h"
#include "layerAuto.h"
#include "log.h"

#include <processthreadsapi.h>

namespace gits {
namespace DirectX {

template <typename InterfaceT, typename BaseWrapperT>
void LegacyGraphicsCommandListPreviewWrapper<InterfaceT, BaseWrapperT>::
    SetWorkGraphMaximumGPUInputRecords(UINT MaxRecords, UINT MaxNodeInputs) {

  auto& manager = CaptureManager::Get();
  if (auto atTopOfStack = AtTopOfStackLocal()) {

    ID3D12GraphicsCommandListPreviewSetWorkGraphMaximumGPUInputRecordsCommand command(
        GetCurrentThreadId(), reinterpret_cast<ID3D12GraphicsCommandListPreview*>(this), MaxRecords,
        MaxNodeInputs);

    UpdateInterface(command.m_Object, this);

    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      reinterpret_cast<InterfaceT*>(command.m_Object.Value)
          ->SetWorkGraphMaximumGPUInputRecords(command.m_MaxRecords.Value,
                                               command.m_MaxNodeInputs.Value);
    }

    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    this->template GetWrappedObject<InterfaceT>()->SetWorkGraphMaximumGPUInputRecords(
        MaxRecords, MaxNodeInputs);
  }
}

template <typename InterfaceT, typename BaseWrapperT>
void LegacyGraphicsCommandListPreviewWrapper<InterfaceT, BaseWrapperT>::ConvertLinearAlgebraMatrix(
    const D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_INFO* pDesc, UINT DescCount) {

  auto& manager = CaptureManager::Get();
  if (auto atTopOfStack = AtTopOfStackLocal()) {

    ID3D12GraphicsCommandListPreviewConvertLinearAlgebraMatrixCommand command(
        GetCurrentThreadId(), reinterpret_cast<ID3D12GraphicsCommandListPreview*>(this), pDesc,
        DescCount);

    UpdateInterface(command.m_Object, this);

    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      reinterpret_cast<InterfaceT*>(command.m_Object.Value)
          ->ConvertLinearAlgebraMatrix(command.m_pDesc.Value, command.m_DescCount.Value);
    }

    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    this->template GetWrappedObject<InterfaceT>()->ConvertLinearAlgebraMatrix(pDesc, DescCount);
  }
}

template class LegacyGraphicsCommandListPreviewWrapper<ID3D12GraphicsCommandListPreviewSdk717,
                                                       ID3D12GraphicsCommandList10Wrapper>;
template class LegacyGraphicsCommandListPreviewWrapper<ID3D12GraphicsCommandListPreviewSdk720,
                                                       ID3D12GraphicsCommandList11Wrapper>;

void ID3D12DevicePreviewSdk717Wrapper::GetLinearAlgebraMatrixConversionDestinationInfo(
    D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DEST_INFO* pDesc) {

  auto& manager = CaptureManager::Get();
  if (auto atTopOfStack = AtTopOfStackLocal()) {

    ID3D12DevicePreviewGetLinearAlgebraMatrixConversionDestinationInfoCommand command(
        GetCurrentThreadId(), reinterpret_cast<ID3D12DevicePreview*>(this), pDesc);

    UpdateInterface(command.m_Object, this);

    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      reinterpret_cast<ID3D12DevicePreviewSdk717*>(command.m_Object.Value)
          ->GetLinearAlgebraMatrixConversionDestinationInfo(command.m_pDesc.Value);
    }

    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    GetWrappedObject<ID3D12DevicePreviewSdk717>()->GetLinearAlgebraMatrixConversionDestinationInfo(
        pDesc);
  }
}

void ID3D12GraphicsCommandList13Sdk621Wrapper::ConvertLinearAlgebraMatrix(
    const D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_INFO* pDesc, UINT DescCount) {

  auto& manager = CaptureManager::Get();
  if (auto atTopOfStack = AtTopOfStackLocal()) {

    ID3D12GraphicsCommandListPreviewConvertLinearAlgebraMatrixCommand command(
        GetCurrentThreadId(), reinterpret_cast<ID3D12GraphicsCommandListPreview*>(this), pDesc,
        DescCount);

    UpdateInterface(command.m_Object, this);

    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      reinterpret_cast<ID3D12GraphicsCommandList13Sdk621*>(command.m_Object.Value)
          ->ConvertLinearAlgebraMatrix(command.m_pDesc.Value, command.m_DescCount.Value);
    }

    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    GetWrappedObject<ID3D12GraphicsCommandList13Sdk621>()->ConvertLinearAlgebraMatrix(pDesc,
                                                                                      DescCount);
  }
}

void ID3D12Device17Sdk621Wrapper::GetLinearAlgebraMatrixConversionDestinationInfo(
    D3D12_LINEAR_ALGEBRA_MATRIX_CONVERSION_DEST_INFO* pDesc) {

  auto& manager = CaptureManager::Get();
  if (auto atTopOfStack = AtTopOfStackLocal()) {

    ID3D12DevicePreviewGetLinearAlgebraMatrixConversionDestinationInfoCommand command(
        GetCurrentThreadId(), reinterpret_cast<ID3D12DevicePreview*>(this), pDesc);

    UpdateInterface(command.m_Object, this);

    for (Layer* layer : manager.GetPreLayers()) {
      layer->Pre(command);
    }

    command.Key = manager.CreateCommandKey();
    if (!command.Skip) {
      reinterpret_cast<ID3D12Device17Sdk621*>(command.m_Object.Value)
          ->GetLinearAlgebraMatrixConversionDestinationInfo(command.m_pDesc.Value);
    }

    for (Layer* layer : manager.GetPostLayers()) {
      layer->Post(command);
    }
  } else {
    GetWrappedObject<ID3D12Device17Sdk621>()->GetLinearAlgebraMatrixConversionDestinationInfo(
        pDesc);
  }
}

HRESULT ID3D12Device17Sdk621Wrapper::SetDefaultPrecompiledShaderCacheSession(
    ID3D12ShaderCacheSession1* pSession, D3D12_SHADER_CACHE_SESSION_SUBOBJECT_FLAGS Flags) {
  static bool logged = false;
  if (!logged) {
    LOG_ERROR << "ID3D12Device17::SetDefaultPrecompiledShaderCacheSession not handled!";
    logged = true;
  }
  ID3D12ShaderCacheSession1* session = pSession;
  if (pSession) {
    IUnknownWrapper* wrapper{};
    HRESULT hr = pSession->QueryInterface(IID_IUnknownWrapper, reinterpret_cast<void**>(&wrapper));
    GITS_ASSERT(hr == S_OK);
    session = wrapper->GetWrappedObject<ID3D12ShaderCacheSession1>();
  }
  return GetWrappedObject<ID3D12Device17Sdk621>()->SetDefaultPrecompiledShaderCacheSession(session,
                                                                                           Flags);
}

namespace {

template <typename WrapperT>
void WrapLegacyPreviewT(REFIID riid, void** object) {
  IUnknownWrapper* wrapper =
      CaptureManager::Get().FindWrapper(*reinterpret_cast<IUnknown**>(object));
  if (!wrapper) {
    wrapper = new WrapperT(riid, *reinterpret_cast<IUnknown**>(object));
    CaptureManager::Get().AddWrapper(wrapper);
  }
  GITS_ASSERT(dynamic_cast<WrapperT*>(wrapper),
              "Object already has a wrapper that does not implement the requested legacy Agility "
              "SDK preview interface");
  *object = wrapper;
}

template <typename WrapperT>
void WrapLegacyPreviewNoStoreT(REFIID riid, void** object) {
  *object = new WrapperT(riid, *reinterpret_cast<IUnknown**>(object));
}

} // namespace

bool WrapLegacyPreview(REFIID riid, void** object) {
  if (riid == __uuidof(ID3D12GraphicsCommandListPreviewSdk720)) {
    if (!IsGraphicsCommandListPreviewSdk720(static_cast<IUnknown*>(*object))) {
      return false;
    }
    WrapLegacyPreviewT<ID3D12GraphicsCommandListPreviewSdk720Wrapper>(riid, object);
  } else if (riid == __uuidof(ID3D12GraphicsCommandListPreviewSdk717)) {
    WrapLegacyPreviewT<ID3D12GraphicsCommandListPreviewSdk717Wrapper>(riid, object);
  } else if (riid == __uuidof(ID3D12DevicePreviewSdk717)) {
    WrapLegacyPreviewT<ID3D12DevicePreviewSdk717Wrapper>(riid, object);
  } else if (riid == __uuidof(ID3D12GraphicsCommandList13Sdk621)) {
    WrapLegacyPreviewT<ID3D12GraphicsCommandList13Sdk621Wrapper>(riid, object);
  } else if (riid == __uuidof(ID3D12Device17Sdk621)) {
    WrapLegacyPreviewT<ID3D12Device17Sdk621Wrapper>(riid, object);
  } else {
    return false;
  }
  return true;
}

bool WrapLegacyPreviewNoStore(REFIID riid, void** object) {
  if (riid == __uuidof(ID3D12GraphicsCommandListPreviewSdk720)) {
    if (!IsGraphicsCommandListPreviewSdk720(static_cast<IUnknown*>(*object))) {
      return false;
    }
    WrapLegacyPreviewNoStoreT<ID3D12GraphicsCommandListPreviewSdk720Wrapper>(riid, object);
  } else if (riid == __uuidof(ID3D12GraphicsCommandListPreviewSdk717)) {
    WrapLegacyPreviewNoStoreT<ID3D12GraphicsCommandListPreviewSdk717Wrapper>(riid, object);
  } else if (riid == __uuidof(ID3D12DevicePreviewSdk717)) {
    WrapLegacyPreviewNoStoreT<ID3D12DevicePreviewSdk717Wrapper>(riid, object);
  } else if (riid == __uuidof(ID3D12GraphicsCommandList13Sdk621)) {
    WrapLegacyPreviewNoStoreT<ID3D12GraphicsCommandList13Sdk621Wrapper>(riid, object);
  } else if (riid == __uuidof(ID3D12Device17Sdk621)) {
    WrapLegacyPreviewNoStoreT<ID3D12Device17Sdk621Wrapper>(riid, object);
  } else {
    return false;
  }
  return true;
}

} // namespace DirectX
} // namespace gits
