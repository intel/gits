// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "debugInfo.h"
#include "log.h"
#include "configurationLib.h"
#include "to_string/enumToStrAuto.h"
#include "to_string/toStr.h"
#include "messageBus.h"

#include <sstream>
#include <memory>
#include <wrl/client.h>

namespace gits {
namespace DirectX {

namespace {

// Flags of the application, restored in Post after the debug flag was added for the call. Pre and
// Post of a command run on the same thread, and these commands can run on several threads at once.
thread_local UINT t_DxgiFactoryFlags{};
thread_local DML_CREATE_DEVICE_FLAGS t_DmlDeviceFlags{};

LogLevel ToLogLevel(D3D12_MESSAGE_SEVERITY severity) {
  switch (severity) {
  case D3D12_MESSAGE_SEVERITY_CORRUPTION:
  case D3D12_MESSAGE_SEVERITY_ERROR:
    return LogLevel::ERR;
  case D3D12_MESSAGE_SEVERITY_WARNING:
    return LogLevel::WARN;
  case D3D12_MESSAGE_SEVERITY_INFO:
    return LogLevel::INFO;
  case D3D12_MESSAGE_SEVERITY_MESSAGE:
    return LogLevel::TRACE;
  }
  return LogLevel::ERR;
}

} // namespace

DebugInfo::DebugInfo()
    : m_ValidationLog(ApiBool::DX,
                      Configurator::Get().common.shared.validation.severity,
                      Configurator::Get().common.shared.validation.log),
      m_CallbackContext(new CallbackContext{}) {
  m_CallbackContext->Instance = this;
  if (Configurator::Get().common.shared.trace.enabled) {
    // The trace layers write TOPIC_LOG messages next to the API call that produced them.
    const PublisherId publisher = Configurator::IsPlayer() ? PUBLISHER_PLAYER : PUBLISHER_RECORDER;
    m_ValidationLog.AddListener([publisher](LogLevel, const std::string& line) {
      MessageBus::get().publish({publisher, TOPIC_LOG},
                                std::make_shared<LogMessage>(LogLevel::TRACE, line));
    });
  }
}

DebugInfo::~DebugInfo() {
  std::lock_guard<std::mutex> lock(m_CallbackContext->Mutex);
  m_CallbackContext->Instance = nullptr;
}

void DebugInfo::CreateDXGIFactory(CreateDXGIFactoryCommand& command) {

  HRESULT hr = ::CreateDXGIFactory2(DXGI_CREATE_FACTORY_DEBUG, command.m_riid.Value,
                                    command.m_ppFactory.Value);
  if (hr == S_OK) {
    command.m_Result.Value = hr;
    command.Skip = true;
  } else {
    LOG_ERROR << "CreateDXGIFactory2 with DXGI_CREATE_FACTORY_DEBUG failed.";
  }
}

void DebugInfo::CreateDXGIFactory1(CreateDXGIFactory1Command& command) {

  HRESULT hr = ::CreateDXGIFactory2(DXGI_CREATE_FACTORY_DEBUG, command.m_riid.Value,
                                    command.m_ppFactory.Value);
  if (hr == S_OK) {
    command.m_Result.Value = hr;
    command.Skip = true;
  } else {
    LOG_ERROR << "CreateDXGIFactory2 with DXGI_CREATE_FACTORY_DEBUG failed.";
  }
}

// The debug flags are added only for the call. Post restores the flags of the application, so that
// the layers that write streams do not record them.
void DebugInfo::CreateDXGIFactory2Pre(CreateDXGIFactory2Command& command) {
  t_DxgiFactoryFlags = command.m_Flags.Value;
  command.m_Flags.Value |= DXGI_CREATE_FACTORY_DEBUG;
}

void DebugInfo::CreateDXGIFactory2Post(CreateDXGIFactory2Command& command) {
  command.m_Flags.Value = t_DxgiFactoryFlags;
}

void DebugInfo::CreateD3D12DevicePre(D3D12CreateDeviceCommand& command) {
  const auto& validation = Configurator::Get().common.shared.validation;

  // Enable D3D12 debug layer
  Microsoft::WRL::ComPtr<ID3D12Debug> debug;
  HRESULT hr = D3D12GetDebugInterface(IID_PPV_ARGS(&debug));
  GITS_ASSERT(hr == S_OK,
              "Common.Shared.Validation.Enabled is set, but the D3D12 debug layer is not "
              "available (D3D12GetDebugInterface for ID3D12Debug failed). Install the Graphics "
              "Tools optional Windows feature.");
  debug->EnableDebugLayer();

  // GPU-based and synchronized command queue validation are set for every device, so that only
  // the configuration decides them. The debug layer enables queue validation by default.
  Microsoft::WRL::ComPtr<ID3D12Debug1> debug1;
  debug.As(&debug1);
  GITS_ASSERT(debug1 || (!validation.gpuValidation && !validation.synchronization),
              "Common.Shared.Validation.GpuValidation or Synchronization is set, but the D3D12 "
              "debug layer does not provide ID3D12Debug1.");
  if (debug1) {
    debug1->SetEnableGPUBasedValidation(validation.gpuValidation);
    debug1->SetEnableSynchronizedCommandQueueValidation(validation.synchronization);
  }

  // Enable DRED
  Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedDataSettings> dredSettings;
  hr = D3D12GetDebugInterface(IID_PPV_ARGS(&dredSettings));
  if (hr != S_OK) {
    LOG_ERROR << "D3D12GetDebugInterface (ID3D12DeviceRemovedExtendedDataSettings) failed.";
    return;
  }
  dredSettings->SetAutoBreadcrumbsEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
  dredSettings->SetPageFaultEnablement(D3D12_DRED_ENABLEMENT_FORCED_ON);
}

void DebugInfo::CreateD3D12DevicePost(D3D12CreateDeviceCommand& command) {
  if (command.m_Result.Value != S_OK) {
    return;
  }

  Microsoft::WRL::ComPtr<ID3D12InfoQueue1> infoQueue;
  ID3D12Device* device = static_cast<ID3D12Device*>(*command.m_ppDevice.Value);
  HRESULT hr = device->QueryInterface(IID_PPV_ARGS(&infoQueue));
  if (hr != S_OK) {
    LOG_DEBUG << "QueryInterface to ID3D12InfoQueue1 failed.";
    return;
  }
  // Info queue filters set by the application or the stream must not hide messages, only
  // Common.Shared.Validation.Severity decides which are logged.
  DWORD callbackCookie{};
  hr = infoQueue->RegisterMessageCallback(DebugMessageCallback,
                                          D3D12_MESSAGE_CALLBACK_IGNORE_FILTERS, m_CallbackContext,
                                          &callbackCookie);
  if (hr != S_OK) {
    LOG_ERROR << "ID3D12InfoQueue1::RegisterMessageCallback failed, polling the info queue "
                 "instead.";
  } else {
    m_D3d12CallbackRegistered = true;
  }

  InitNvApiValidation(device);
}

void DebugInfo::CreateDMLDevicePre(DMLCreateDeviceCommand& command) {
  t_DmlDeviceFlags = command.m_flags.Value;
  command.m_flags.Value |= DML_CREATE_DEVICE_FLAG_DEBUG;
}

void DebugInfo::CreateDMLDevicePost(DMLCreateDeviceCommand& command) {
  command.m_flags.Value = t_DmlDeviceFlags;
}

void DebugInfo::CreateDMLDevice1Pre(DMLCreateDevice1Command& command) {
  t_DmlDeviceFlags = command.m_flags.Value;
  command.m_flags.Value |= DML_CREATE_DEVICE_FLAG_DEBUG;
}

void DebugInfo::CreateDMLDevice1Post(DMLCreateDevice1Command& command) {
  command.m_flags.Value = t_DmlDeviceFlags;
}

void DebugInfo::CheckDXGIDebugInfo(Command& command, IUnknown* object) {
  Microsoft::WRL::ComPtr<IDXGIInfoQueue> infoQueue;
  HRESULT hr = object->QueryInterface(IID_PPV_ARGS(&infoQueue));
  if (hr != S_OK) {
    Microsoft::WRL::ComPtr<IDXGIDeviceSubObject> deviceSubObject;
    hr = object->QueryInterface(IID_PPV_ARGS(&deviceSubObject));
    if (hr == S_OK) {
      Microsoft::WRL::ComPtr<IDXGIDevice> device;
      hr = deviceSubObject->QueryInterface(IID_PPV_ARGS(&device));
      if (hr == S_OK) {
        hr = device->QueryInterface(IID_PPV_ARGS(&infoQueue));
      }
    }
  }

  if (!infoQueue.Get()) {
    return;
  }

  UINT64 numStoredMessages = infoQueue->GetNumStoredMessages(DXGI_DEBUG_ALL);
  for (UINT64 i = 0; i < numStoredMessages; ++i) {
    SIZE_T size = 0;
    hr = infoQueue->GetMessage(DXGI_DEBUG_ALL, i, nullptr, &size);
    if (hr != S_FALSE) {
      continue;
    }
    std::unique_ptr<char[]> messageBytes(new char[size]);
    DXGI_INFO_QUEUE_MESSAGE* message =
        reinterpret_cast<DXGI_INFO_QUEUE_MESSAGE*>(messageBytes.get());
    hr = infoQueue->GetMessage(DXGI_DEBUG_ALL, i, message, &size);
    // D3D12 messages are reported through the D3D12 info queue
    if (hr != S_OK || message->Producer == DXGI_DEBUG_D3D12 ||
        !IsLogged(static_cast<D3D12_MESSAGE_SEVERITY>(message->Severity))) {
      continue;
    }
    std::string messageId = std::to_string(message->ID);
    if (message->Producer == DXGI_DEBUG_DXGI) {
      messageId = "DXGI-" + messageId;
    }
    LogValidationMessage(static_cast<D3D12_MESSAGE_SEVERITY>(message->Severity), messageId,
                         message->pDescription);
  }
  infoQueue->ClearStoredMessages(DXGI_DEBUG_ALL);
}

void DebugInfo::CheckD3D12DebugInfo(Command& command, IUnknown* object) {
  FlushNvApiValidation(object);

  if (m_D3d12CallbackRegistered) {
    return;
  }

  Microsoft::WRL::ComPtr<ID3D12InfoQueue> infoQueue;
  HRESULT hr = object->QueryInterface(IID_PPV_ARGS(&infoQueue));
  if (hr != S_OK) {
    Microsoft::WRL::ComPtr<ID3D12DeviceChild> deviceChild;
    hr = object->QueryInterface(IID_PPV_ARGS(&deviceChild));
    if (hr == S_OK) {
      Microsoft::WRL::ComPtr<ID3D12Device> device;
      hr = deviceChild->QueryInterface(IID_PPV_ARGS(&device));
      if (hr == S_OK) {
        hr = device->QueryInterface(IID_PPV_ARGS(&infoQueue));
      }
    }
  }
  if (!infoQueue.Get()) {
    return;
  }

  UINT64 numStoredMessages = infoQueue->GetNumStoredMessages();
  if (numStoredMessages != UINT64_MAX) {
    for (UINT64 i = 0; i < numStoredMessages; ++i) {
      SIZE_T size = 0;
      HRESULT hr = infoQueue->GetMessage(i, nullptr, &size);
      if (hr == S_FALSE) {
        std::unique_ptr<char[]> messageBytes(new char[size]);
        D3D12_MESSAGE* message = reinterpret_cast<D3D12_MESSAGE*>(messageBytes.get());
        hr = infoQueue->GetMessage(i, message, &size);
        if (hr == S_OK && IsLogged(message->Severity)) {
          const std::string messageId = std::to_string(message->ID);
          LogValidationMessage(message->Severity, messageId, message->pDescription);
        }
      }
    }
    infoQueue->ClearStoredMessages();
  }
}

void __stdcall DebugInfo::DebugMessageCallback(D3D12_MESSAGE_CATEGORY category,
                                               D3D12_MESSAGE_SEVERITY severity,
                                               D3D12_MESSAGE_ID id,
                                               LPCSTR description,
                                               void* context) {
  auto* callbackContext = static_cast<CallbackContext*>(context);
  std::lock_guard<std::mutex> lock(callbackContext->Mutex);
  DebugInfo* debugInfo = callbackContext->Instance;
  // The callback ignores the info queue filters, so most messages are filtered out here.
  if (!debugInfo || !debugInfo->IsLogged(severity)) {
    return;
  }
  const std::string messageId = std::to_string(id);
  debugInfo->LogValidationMessage(severity, messageId, description);
}

void __stdcall DebugInfo::NvApiDebugMessageCallback(
    void* context,
    NVAPI_D3D12_RAYTRACING_VALIDATION_MESSAGE_SEVERITY severity,
    const char* messageCode,
    const char* message,
    const char* messageDetails) {
  std::string description;
  description = "NvAPI code: ";
  description += messageCode;
  description += ", message: ";
  description += message;
  description += ", details: ";
  description += messageDetails;

  D3D12_MESSAGE_SEVERITY d3d12Severity = D3D12_MESSAGE_SEVERITY_ERROR;
  if (severity == NVAPI_D3D12_RAYTRACING_VALIDATION_MESSAGE_SEVERITY_WARNING) {
    d3d12Severity = D3D12_MESSAGE_SEVERITY_WARNING;
  } else if (severity != NVAPI_D3D12_RAYTRACING_VALIDATION_MESSAGE_SEVERITY_ERROR) {
    LOG_ERROR << "Unknown NvAPI message severity: " << severity;
  }

  auto* callbackContext = static_cast<CallbackContext*>(context);
  std::lock_guard<std::mutex> lock(callbackContext->Mutex);
  DebugInfo* debugInfo = callbackContext->Instance;
  if (!debugInfo) {
    return;
  }
  debugInfo->LogValidationMessage(d3d12Severity, messageCode, description.c_str());
}

bool DebugInfo::IsLogged(D3D12_MESSAGE_SEVERITY severity) const {
  return m_ValidationLog.IsLogged(ToLogLevel(severity));
}

void DebugInfo::LogValidationMessage(D3D12_MESSAGE_SEVERITY severity,
                                     const std::string& messageId,
                                     const char* message) {
  m_ValidationLog.Log(ToLogLevel(severity), messageId, message ? message : "");
}

void DebugInfo::CheckD3D12DeviceRemoval(Command& command, IUnknown* object) {
  Microsoft::WRL::ComPtr<ID3D12Device> device;
  HRESULT hr = object->QueryInterface(IID_PPV_ARGS(&device));
  if (hr != S_OK) {
    Microsoft::WRL::ComPtr<ID3D12DeviceChild> deviceChild;
    HRESULT hr = object->QueryInterface(IID_PPV_ARGS(&deviceChild));
    if (hr == S_OK) {
      hr = deviceChild->GetDevice(IID_PPV_ARGS(&device));
    }
  }
  if (!device.Get()) {
    return;
  }

  HRESULT deviceRemovedReason = device->GetDeviceRemovedReason();
  if (deviceRemovedReason == S_OK) {
    return;
  }

  static bool dredPrinted = false;
  if (dredPrinted) {
    return;
  }
  dredPrinted = true;

  Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedData> dred0;
  Microsoft::WRL::ComPtr<ID3D12DeviceRemovedExtendedData2> dred2;
  hr = device->QueryInterface(IID_PPV_ARGS(&dred2));
  if (hr != S_OK) {
    hr = device->QueryInterface(IID_PPV_ARGS(&dred0));
    if (hr != S_OK) {
      throw std::runtime_error("D3D12 Device Removed. Stopping.");
    }
  }

  InitDredLog();

  ID3D12DeviceRemovedExtendedData* dred{};
  if (dred2.Get()) {
    D3D12_DRED_DEVICE_STATE deviceState = dred2->GetDeviceState();
    m_DredFile << "DRED Device State: " << deviceState << "\n\n";
    dred = dred2.Get();
  } else {
    dred = dred0.Get();
  }

  D3D12_DRED_AUTO_BREADCRUMBS_OUTPUT breadcrumbsOutput;
  GITS_ASSERT(dred != nullptr);
  hr = dred->GetAutoBreadcrumbsOutput(&breadcrumbsOutput);
  if (hr == S_OK) {
    LogDredBreadcrumbs(breadcrumbsOutput.pHeadAutoBreadcrumbNode);
  }

  m_DredFile << "\n";

  D3D12_DRED_PAGE_FAULT_OUTPUT pageFaultOutput;
  hr = dred->GetPageFaultAllocationOutput(&pageFaultOutput);
  if (hr == S_OK) {
    LogDredPageFaults(pageFaultOutput);
  }
  m_DredFile.flush();
}

void DebugInfo::InitDredLog() {
  if (m_DredFile.is_open()) {
    return;
  }

  std::filesystem::path outputTracePath = Configurator::Get().common.player.outputTracePath;
  std::string streamDir = Configurator::Get().common.player.streamDir.filename().string();
  std::string filenameBase = outputTracePath.string() + streamDir + "_dred";
  std::string fileNum;
  std::string fileExt = ".txt";
  for (int i = 1;; ++i) {
    if (!std::filesystem::exists(filenameBase + fileNum + fileExt)) {
      break;
    }
    fileNum = std::to_string(i);
  }
  m_DredFile.open(filenameBase + fileNum + fileExt);
}

void DebugInfo::LogDredBreadcrumbs(const D3D12_AUTO_BREADCRUMB_NODE* headNode) {
  if (!headNode) {
    return;
  }

  m_DredFile << "DRED Breadcrumb Report\n";

  const D3D12_AUTO_BREADCRUMB_NODE* node = headNode;
  while (node) {
    unsigned nExecuted = node->pLastBreadcrumbValue ? *node->pLastBreadcrumbValue : 0;
    bool hasFinished = (nExecuted > 0) && (nExecuted == node->BreadcrumbCount);

    std::string cmdListName("O");
    if (node->pCommandListDebugNameA) {
      cmdListName = std::string(node->pCommandListDebugNameA);
    } else if (node->pCommandListDebugNameW) {
      std::wstring cmdListNameW = std::wstring(node->pCommandListDebugNameW);
      cmdListName = std::string(cmdListNameW.begin(), cmdListNameW.end());
    }
    std::string cmdQueueName;
    if (node->pCommandQueueDebugNameA) {
      cmdQueueName = std::string(node->pCommandQueueDebugNameA);
    } else if (node->pCommandQueueDebugNameW) {
      std::wstring cmdQueueNameW = std::wstring(node->pCommandQueueDebugNameW);
      cmdQueueName = std::string(cmdQueueNameW.begin(), cmdQueueNameW.end());
    }

    m_DredFile << "  Breadcrumb Node:\n";
    m_DredFile << "    Finished: " << (hasFinished ? "Yes" : "No") << "\n";
    if (!hasFinished && (nExecuted > 0)) {
      m_DredFile << "    Last Executed Operation: " << toStr(node->pCommandHistory[nExecuted - 1])
                 << "\n";
    }
    m_DredFile << "    Command Queue: " << cmdQueueName << "\n";
    m_DredFile << "    Command List: " << cmdListName << "\n";
    m_DredFile << "    Operations Executed: " << nExecuted << " out of " << node->BreadcrumbCount
               << "\n";
    m_DredFile << "    Operations (" << node->BreadcrumbCount << "):\n";
    unsigned lastExecuted = UINT_MAX;
    if (nExecuted && nExecuted != node->BreadcrumbCount) {
      lastExecuted = nExecuted - 1;
    }
    for (unsigned i = 0; i < node->BreadcrumbCount; ++i) {
      if (node->pCommandHistory[i] != 0) {
        m_DredFile << "      " << i << ": " << toStr(node->pCommandHistory[i])
                   << (i == lastExecuted ? " LAST EXECUTED" : "") << "\n";
      }
    }

    node = node->pNext;
  }
  m_DredFile.flush();
}

void DebugInfo::LogDredPageFaults(const D3D12_DRED_PAGE_FAULT_OUTPUT& pageFaultOutput) {
  auto printAllocationNodes = [&](const D3D12_DRED_ALLOCATION_NODE* headNode) {
    if (!headNode) {
      return;
    }
    const D3D12_DRED_ALLOCATION_NODE* node = headNode;
    while (node != nullptr) {
      std::string objName;
      if (node->ObjectNameA) {
        objName = std::string(node->ObjectNameA);
      } else if (node->ObjectNameW) {
        std::wstring objNameW = std::wstring(node->ObjectNameW);
        objName = std::string(objNameW.begin(), objNameW.end());
      }
      m_DredFile << "      " << objName << "\n";
      m_DredFile << "        Type: " << node->AllocationType << "\n";

      node = node->pNext;
    }
  };

  m_DredFile << "DRED Page Fault Report:\n";
  m_DredFile << "  GPU Virtual Address: ";
  m_DredFile << std::hex << pageFaultOutput.PageFaultVA << std::dec << "\n";
  m_DredFile << "  Recent Freed Allocations:\n";
  printAllocationNodes(pageFaultOutput.pHeadRecentFreedAllocationNode);
  m_DredFile << "  Existing Allocations:\n";
  printAllocationNodes(pageFaultOutput.pHeadExistingAllocationNode);
}

void DebugInfo::InitNvApiValidation(ID3D12Device* device) {
  auto status = NvAPI_Initialize();
  if (status == NVAPI_LIBRARY_NOT_FOUND || status == NVAPI_NVIDIA_DEVICE_NOT_FOUND) {
    return;
  } else if (status != NVAPI_OK) {
    LOG_ERROR << "NvAPI_Initialize failed! NvAPI Raytracing Validation not enabled";
    return;
  }

  Microsoft::WRL::ComPtr<ID3D12Device5> device5{};
  device->QueryInterface(IID_PPV_ARGS(&device5));
  if (!device5) {
    LOG_ERROR << "ID3D12Device5 not available! NvAPI Raytracing Validation not enabled";
    return;
  }

  status = NvAPI_D3D12_EnableRaytracingValidation(device5.Get(),
                                                  NVAPI_D3D12_RAYTRACING_VALIDATION_FLAG_NONE);
  if (status == NVAPI_OK) {
    void* handle{};
    status = NvAPI_D3D12_RegisterRaytracingValidationMessageCallback(
        device5.Get(), NvApiDebugMessageCallback, m_CallbackContext, &handle);
    if (status != NVAPI_OK) {
      LOG_ERROR << "NvAPI_D3D12_RegisterRaytracingValidationMessageCallback failed! Status: "
                << status;
    } else {
      m_NvApiCallbackRegistered = true;
    }
  } else if (status == NVAPI_ACCESS_DENIED) {
    LOG_ERROR << "NvAPI_D3D12_EnableRaytracingValidation failed! Environment variables: "
                 "NV_ALLOW_RAYTRACING_VALIDATION needs to be set to 1";
  } else {
    LOG_ERROR << "NvAPI_D3D12_EnableRaytracingValidation failed! Status: " << status;
  }
}

void DebugInfo::FlushNvApiValidation(IUnknown* object) {
  if (!m_NvApiCallbackRegistered) {
    return;
  }

  Microsoft::WRL::ComPtr<ID3D12Device> device;
  object->QueryInterface(IID_PPV_ARGS(&device));
  if (!device) {
    Microsoft::WRL::ComPtr<ID3D12DeviceChild> deviceChild;
    object->QueryInterface(IID_PPV_ARGS(&deviceChild));
    if (!deviceChild) {
      return;
    }
    deviceChild->GetDevice(IID_PPV_ARGS(&device));
    if (!device) {
      return;
    }
  }

  Microsoft::WRL::ComPtr<ID3D12Device5> device5;
  device->QueryInterface(IID_PPV_ARGS(&device5));
  if (!device5) {
    return;
  }
  NvAPI_D3D12_FlushRaytracingValidationMessages(device5.Get());
}

} // namespace DirectX
} // namespace gits
