// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "nvapi.h"
#include "validationLog.h"

#include <fstream>
#include <mutex>
#include <string>

namespace gits {
namespace DirectX {

class DebugInfo {

public:
  DebugInfo();
  ~DebugInfo();
  DebugInfo(const DebugInfo&) = delete;
  DebugInfo& operator=(const DebugInfo&) = delete;

  void CreateDXGIFactory(CreateDXGIFactoryCommand& command);
  void CreateDXGIFactory1(CreateDXGIFactory1Command& command);
  void CreateDXGIFactory2Pre(CreateDXGIFactory2Command& command);
  void CreateDXGIFactory2Post(CreateDXGIFactory2Command& command);
  void CreateD3D12DevicePre(D3D12CreateDeviceCommand& command);
  void CreateD3D12DevicePost(D3D12CreateDeviceCommand& command);
  void CreateDMLDevicePre(DMLCreateDeviceCommand& command);
  void CreateDMLDevicePost(DMLCreateDeviceCommand& command);
  void CreateDMLDevice1Pre(DMLCreateDevice1Command& command);
  void CreateDMLDevice1Post(DMLCreateDevice1Command& command);
  void CheckDXGIDebugInfo(Command& command, IUnknown* object);
  void CheckD3D12DebugInfo(Command& command, IUnknown* object);
  void CheckD3D12DeviceRemoval(Command& command, IUnknown* object);

private:
  // Passed to the D3D12 and NvAPI message callbacks, which are never unregistered. The runtimes
  // can call them after DebugInfo is destroyed, while the remaining objects are released, so the
  // context is never freed and Instance is cleared when DebugInfo is destroyed.
  struct CallbackContext {
    std::mutex Mutex;
    DebugInfo* Instance{};
  };

  static void __stdcall DebugMessageCallback(D3D12_MESSAGE_CATEGORY category,
                                             D3D12_MESSAGE_SEVERITY severity,
                                             D3D12_MESSAGE_ID id,
                                             LPCSTR description,
                                             void* context);
  static void __stdcall NvApiDebugMessageCallback(
      void* userData,
      NVAPI_D3D12_RAYTRACING_VALIDATION_MESSAGE_SEVERITY severity,
      const char* messageCode,
      const char* message,
      const char* messageDetails);
  bool IsLogged(D3D12_MESSAGE_SEVERITY severity) const;
  void LogValidationMessage(D3D12_MESSAGE_SEVERITY severity,
                            const std::string& messageId,
                            const char* message);
  void InitDredLog();
  void LogDredBreadcrumbs(const D3D12_AUTO_BREADCRUMB_NODE* headNode);
  void LogDredPageFaults(const D3D12_DRED_PAGE_FAULT_OUTPUT& pageFaultOutput);
  void InitNvApiValidation(ID3D12Device* device);
  void FlushNvApiValidation(IUnknown* object);

  ValidationLog m_ValidationLog;
  CallbackContext* m_CallbackContext{};
  bool m_D3d12CallbackRegistered{};
  bool m_NvApiCallbackRegistered{};
  std::ofstream m_DredFile{};
};

} // namespace DirectX
} // namespace gits
