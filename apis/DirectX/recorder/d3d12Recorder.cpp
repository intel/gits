// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "d3d12Recorder.h"
#include "captureManager.h"
#include "log.h"
#include "configurator.h"

#include <mutex>

namespace gits {
namespace DirectX {

void RecorderWrapper::ExchangeDXGIDispatchTables(const DXGIDispatchTable& systemTable,
                                                 DXGIDispatchTable& wrapperTable) {
  CaptureManager::Get().ExchangeDXGIDispatchTables(systemTable, wrapperTable);
}

void RecorderWrapper::ExchangeD3D12DispatchTables(const D3D12DispatchTable& systemTable,
                                                  D3D12DispatchTable& wrapperTable) {
  CaptureManager::Get().ExchangeD3D12DispatchTables(systemTable, wrapperTable);
}

void RecorderWrapper::ExchangeDStorageDispatchTables(const DStorageDispatchTable& systemTable,
                                                     DStorageDispatchTable& wrapperTable) {
  CaptureManager::Get().ExchangeDStorageDispatchTables(systemTable, wrapperTable);
}

} // namespace DirectX
} // namespace gits

std::unique_ptr<gits::DirectX::RecorderWrapper> g_recorderWrapper;

gits::DirectX::IRecorderWrapper* __stdcall GITSRecorderD3D12() {
  static std::once_flag s_created;
  std::call_once(s_created, [] {
    try {
      g_recorderWrapper = std::make_unique<gits::DirectX::RecorderWrapper>();
    } catch (const std::exception& ex) {
      LOG_ERROR << "Cannot initialize recorder: " << ex.what() << std::endl;
      exit(EXIT_FAILURE);
    }
    // Created here so concurrent first calls from both interceptors wait for it.
    gits::DirectX::CaptureManager::Get();
  });
  gits::Configurator::Instance().LogUnspportedConfigUsage(gits::ApiBool::DX);
  return g_recorderWrapper.get();
}
