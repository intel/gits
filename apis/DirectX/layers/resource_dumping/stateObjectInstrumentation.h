// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "stateObjectTracker.h"

#include <d3d12.h>
#include <wrl/client.h>
#include <functional>
#include <string>
#include <unordered_map>
#include <vector>

namespace gits {
namespace DirectX {

// Creates copies of raytracing state objects with instrumented shaders, which record the
// descriptors they access, and makes shader tables refer to the shaders of the copies.
class StateObjectInstrumentation {
public:
  struct StateObject {
    ObjectKey Key{};
    // Empty if the state object can't be created
    Microsoft::WRL::ComPtr<ID3D12StateObject> Object;
    std::string Error;
    // DXIL libraries whose shaders access resources but are left as they are, with the reasons.
    // Includes the ones of the collections and of the state object it is grown from.
    std::vector<std::string> Notes;
    // Number of the instrumented DXIL libraries, counted the same way
    unsigned InstrumentedLibraries{};
  };

  struct RootSignatures {
    // Returns the root signature that binds the buffer of instrumented shaders in addition to
    // what a global root signature binds. Returns null with the error set if there is none.
    std::function<ID3D12RootSignature*(ObjectKey key, std::string& error)> GetGlobal;
    // Returns a local root signature, null if it is not known
    std::function<ID3D12RootSignature*(ObjectKey key)> GetLocal;
  };

public:
  // Mirrors the state object, the state object it is grown from and its collections. Results
  // are cached by the state object and the configuration of the instrumentation pass.
  const StateObject& GetStateObject(ID3D12Device* device,
                                    const StateObjectTracker::StateObject& stateObject,
                                    const std::string& passConfig,
                                    const RootSignatures& rootSignatures);
  void DestroyStateObject(ObjectKey key);

  // Replaces the shader identifiers of the original state object in the shader tables by the
  // ones of the instrumented state object. The shader tables are modified in place, so they
  // have to be copies made for the command, in the unordered access state.
  // exportNames - names of the exports the shader tables can refer to
  // keepAlive - objects the recorded commands use
  // Returns false with the error set if the shader tables can't be patched, nothing is
  // recorded into the command list then.
  bool PatchShaderTables(ID3D12GraphicsCommandList* commandList,
                         ID3D12Device* device,
                         ID3D12StateObject* original,
                         ID3D12StateObject* instrumented,
                         const std::vector<std::wstring>& exportNames,
                         const D3D12_DISPATCH_RAYS_DESC& desc,
                         std::vector<Microsoft::WRL::ComPtr<IUnknown>>& keepAlive,
                         std::string& error);

private:
  void Create(ID3D12Device* device,
              const StateObjectTracker::StateObject& stateObject,
              const std::string& passConfig,
              const RootSignatures& rootSignatures,
              StateObject& result);
  bool InitializePatching(ID3D12Device* device, std::string& error);

private:
  std::unordered_map<std::string, StateObject> m_StateObjects;
  Microsoft::WRL::ComPtr<ID3D12RootSignature> m_PatchRootSignature;
  Microsoft::WRL::ComPtr<ID3D12PipelineState> m_PatchPipelineState;
  std::string m_PatchError;
};

} // namespace DirectX
} // namespace gits
