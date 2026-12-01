// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "iunknownWrapper.h"

#include <unordered_map>
#include <vector>
#include <mutex>
#include <wrl/client.h>

namespace gits {
namespace DirectX {

class InterceptorCustomizationLayer : public Layer {
public:
  InterceptorCustomizationLayer() : Layer("InterceptorCustomization") {}

  void Post(IDXGISwapChainGetBufferCommand& command) override;
  void Pre(IUnknownReleaseCommand& command) override;
  void Post(IUnknownReleaseCommand& command) override;
  void Pre(IDXGISwapChainResizeBuffersCommand& command) override;
  void Post(IDXGISwapChainResizeBuffersCommand& command) override;
  void Pre(IDXGISwapChain3ResizeBuffers1Command& command) override;
  void Post(IDXGISwapChain3ResizeBuffers1Command& command) override;

  void Pre(D3D12CreateDeviceCommand& command) override;
  void Post(D3D12CreateDeviceCommand& command) override;
  void Post(ID3D12DeviceFactoryCreateDeviceCommand& command) override;

private:
  void RemoveSwapChainBufferWrappersOnResize(ObjectKey swapChainKey);
  void HoldDxgiParents(IUnknown* object);
  void ReleaseDxgiParents();

  std::unordered_map<ObjectKey, ObjectKey> m_SwapChainByBufferKey;
  std::unordered_map<ObjectKey, std::unordered_set<IUnknown*>> m_BuffersBySwapChainKey;
  std::mutex m_Mutex;
  static thread_local std::vector<Microsoft::WRL::ComPtr<IDXGIObject>> m_DxgiParents;
  std::mutex m_DxgiParentsMutex;
};

} // namespace DirectX
} // namespace gits
