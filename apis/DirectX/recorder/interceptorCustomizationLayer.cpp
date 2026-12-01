// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "interceptorCustomizationLayer.h"
#include "arguments.h"
#include "wrapperUtils.h"
#include "captureManager.h"
#include "intelExtensionsWrappers.h"
#include "log.h"

#include <wrl/client.h>

namespace gits {
namespace DirectX {

thread_local std::vector<Microsoft::WRL::ComPtr<IDXGIObject>>
    InterceptorCustomizationLayer::m_DxgiParents;

void InterceptorCustomizationLayer::Post(IDXGISwapChainGetBufferCommand& c) {
  if (c.m_Result.Value == S_OK) {
    std::lock_guard<std::mutex> lock(m_Mutex);
    m_SwapChainByBufferKey[c.m_ppSurface.Key] = c.m_Object.Key;
    m_BuffersBySwapChainKey[c.m_Object.Key].insert(static_cast<IUnknown*>(*c.m_ppSurface.Value));
  }
}

void InterceptorCustomizationLayer::Pre(IUnknownReleaseCommand& c) {
  // Handle swap chain buffers shared reference count
  // Needs to be done in pre layer, because objects need to be alive for RemoveWrapper call

  c.m_Object.Value->AddRef();
  auto result = c.m_Object.Value->Release();
  if (result != 1) {
    return;
  }

  HoldDxgiParents(c.m_Object.Value);

  std::lock_guard<std::mutex> lock(m_Mutex);
  auto itSwapChain = m_SwapChainByBufferKey.find(c.m_Object.Key);
  if (itSwapChain == m_SwapChainByBufferKey.end()) {
    return;
  }
  auto itBuffers = m_BuffersBySwapChainKey.find(itSwapChain->second);
  if (itBuffers == m_BuffersBySwapChainKey.end()) {
    return;
  }

  for (IUnknown* bufferObject : itBuffers->second) {
    // Buffer which is currently beeing released is removed in IUnknownWrapper::Release
    if (bufferObject == c.m_Object.Value) {
      continue;
    }
    auto* bufferWrapper = CaptureManager::Get().FindWrapper(bufferObject);
    GITS_ASSERT(bufferWrapper != nullptr, "Can't remove a nonexistent buffer wrapper.");
    m_SwapChainByBufferKey.erase(bufferWrapper->GetKey());
    CaptureManager::Get().RemoveWrapper(bufferWrapper);
  }
  m_SwapChainByBufferKey.erase(itSwapChain);
  m_BuffersBySwapChainKey.erase(itBuffers);
}

void InterceptorCustomizationLayer::Post(IUnknownReleaseCommand& c) {
  if (!m_DxgiParents.empty()) {
    ReleaseDxgiParents();
  }
}

void InterceptorCustomizationLayer::HoldDxgiParents(IUnknown* object) {
  Microsoft::WRL::ComPtr<IDXGIObject> child;
  if (FAILED(object->QueryInterface(IID_PPV_ARGS(&child)))) {
    return;
  }
  Microsoft::WRL::ComPtr<IDXGIObject> parent;
  while (SUCCEEDED(child->GetParent(IID_PPV_ARGS(&parent)))) {
    m_DxgiParents.push_back(parent);
    child = std::move(parent);
  }
}

void InterceptorCustomizationLayer::ReleaseDxgiParents() {
  std::lock_guard<std::mutex> lock(m_DxgiParentsMutex);
  for (Microsoft::WRL::ComPtr<IDXGIObject>& parent : m_DxgiParents) {
    parent->AddRef();
    if (parent->Release() == 1) {
      IUnknownWrapper* wrapper = CaptureManager::Get().FindWrapper(parent.Get());
      if (wrapper) {
        CaptureManager::Get().RemoveWrapper(wrapper);
        delete wrapper;
      }
    }
    parent.Reset();
  }
  m_DxgiParents.clear();
}

void InterceptorCustomizationLayer::RemoveSwapChainBufferWrappersOnResize(ObjectKey swapChainKey) {
  // XeFG keeps an extra reference on swap chain buffers and drops it internally on resize.
  // Should be done in pre call, removing wrappers in post could to late
  // for object creation in other threads.

  auto itBuffers = m_BuffersBySwapChainKey.find(swapChainKey);
  if (itBuffers == m_BuffersBySwapChainKey.end()) {
    return;
  }

  for (IUnknown* bufferObject : itBuffers->second) {
    auto* bufferWrapper = CaptureManager::Get().FindWrapper(bufferObject);
    GITS_ASSERT(bufferWrapper != nullptr, "Can't remove a nonexistent buffer wrapper.");
    m_SwapChainByBufferKey.erase(bufferWrapper->GetKey());
    CaptureManager::Get().RemoveWrapper(bufferWrapper);
  }
  m_BuffersBySwapChainKey.erase(itBuffers);
}

void InterceptorCustomizationLayer::Pre(IDXGISwapChainResizeBuffersCommand& c) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  RemoveSwapChainBufferWrappersOnResize(c.m_Object.Key);
}

void InterceptorCustomizationLayer::Post(IDXGISwapChainResizeBuffersCommand& c) {
  if (c.m_Result.Value != S_OK) {
    LOG_ERROR << "Failed IDXGISwapChain::ResizeBuffers not handled - swap chain buffer wrappers "
                 "removed!";
  }
}

void InterceptorCustomizationLayer::Pre(IDXGISwapChain3ResizeBuffers1Command& c) {
  std::lock_guard<std::mutex> lock(m_Mutex);
  RemoveSwapChainBufferWrappersOnResize(c.m_Object.Key);
}

void InterceptorCustomizationLayer::Post(IDXGISwapChain3ResizeBuffers1Command& c) {
  if (c.m_Result.Value != S_OK) {
    LOG_ERROR << "Failed IDXGISwapChain3::ResizeBuffers1 not handled - swap chain buffer wrappers "
                 "removed!";
  }
}

void InterceptorCustomizationLayer::Pre(D3D12CreateDeviceCommand& command) {
  Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
  if (command.m_pAdapter.Value) {
    command.m_pAdapter.Value->QueryInterface(IID_PPV_ARGS(&adapter));
  }
  if (!adapter) {
    Microsoft::WRL::ComPtr<IDXGIFactory1> factory;
    HRESULT hr = CreateDXGIFactory1(IID_PPV_ARGS(&factory));
    GITS_ASSERT(hr == S_OK);
    hr = factory->EnumAdapters(0, &adapter);
    GITS_ASSERT(hr == S_OK);
  }

  DXGI_ADAPTER_DESC desc{};
  HRESULT hr = adapter->GetDesc(&desc);
  GITS_ASSERT(hr == S_OK);

  CaptureManager::Get().LoadIntelExtension(desc.VendorId, desc.DeviceId);
}

void InterceptorCustomizationLayer::Post(D3D12CreateDeviceCommand& command) {
  CaptureManager::Get().InterceptDirectMLFunctions();
  CaptureManager::Get().InterceptXessFunctions();
  CaptureManager::Get().InterceptXellFunctions();
  CaptureManager::Get().InterceptXefgFunctions();
}

void InterceptorCustomizationLayer::Post(ID3D12DeviceFactoryCreateDeviceCommand& command) {
  CaptureManager::Get().InterceptDirectMLFunctions();
}

} // namespace DirectX
} // namespace gits
