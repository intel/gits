// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "commandsAuto.h"
#include "commandsCustom.h"

#include <d3d12.h>
#include <array>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace gits {
namespace DirectX {

// Tracks state objects for dumping: their descriptions, the local root signatures of their
// exports and the export names of shader identifiers.
//
// Arguments come from the stream, so commands are tracked even when skipped (e.g. state object
// creation moved to a worker thread by MultithreadedShaderCompilationScheduleLayer).
class StateObjectTracker {
public:
  using ShaderIdentifier = std::array<uint8_t, D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES>;

  struct LocalRootSignature {
    // Empty if the export has no local root signature
    ObjectKey Key{};
    // false if the local root signature can't be determined from the state object description,
    // e.g. it is declared in a DXIL library
    bool Known{true};

    bool operator==(const LocalRootSignature&) const = default;
  };

  struct StateObject {
    ObjectKey Key{};
    // Description passed to CreateStateObject or the addition passed to AddToStateObject
    std::unique_ptr<D3D12_STATE_OBJECT_DESC_Argument> Desc;
    // State object passed to AddToStateObject
    ObjectKey GrownFromKey{};
    std::shared_ptr<const StateObject> GrownFrom;
    std::vector<std::shared_ptr<const StateObject>> Collections;
    // Set if the state object it was grown from or any of its collections is not tracked
    bool HasUnknownDependencies{};

    std::unordered_map<std::wstring, LocalRootSignature> LocalRootSignaturesByExport;
    // Used for exports missing from LocalRootSignaturesByExport, e.g. exports of DXIL libraries
    // that export all their symbols
    LocalRootSignature DefaultLocalRootSignature;
    bool HasUnknownExports{};

    LocalRootSignature GetLocalRootSignature(const std::wstring& exportName) const;
    // Visits each state object once, before its growth parent and collections.
    void Visit(const std::function<void(const StateObject&)>& visitor) const;
    // Walks the state object, the state object it was grown from and its collections without
    // recursion. enter decides whether to visit the dependencies of a state object, leave is
    // called for an entered state object after its dependencies.
    void Visit(const std::function<bool(const StateObject&)>& enter,
               const std::function<void(const StateObject&)>& leave) const;
    // Returns false if some of the DXIL libraries the state object consists of are not known
    bool GetLibraries(std::vector<D3D12_SHADER_BYTECODE>& libraries) const;
  };

public:
  void CreateStateObject(ID3D12Device5CreateStateObjectCommand& c);
  void AddToStateObject(ID3D12Device7AddToStateObjectCommand& c);
  void QueryInterface(IUnknownQueryInterfaceCommand& c);
  void GetShaderIdentifier(ID3D12StateObjectPropertiesGetShaderIdentifierCommand& c);
  void DestroyInterface(ObjectKey key);
  // key may be the key of any interface of the state object
  std::shared_ptr<const StateObject> GetStateObject(ObjectKey key) const;
  // Shader identifiers are the ones from the stream. An identifier can be shared by exports of
  // several state objects, the exports of preferredStateObjects are looked up first.
  std::optional<std::wstring> GetExportName(
      const ShaderIdentifier& identifier,
      const std::unordered_set<ObjectKey>& preferredStateObjects) const;
  // Names of the exports shader identifiers were retrieved for, of all the state objects
  std::vector<std::wstring> GetExportNames() const;

private:
  struct ShaderExport {
    ObjectKey StateObjectKey{};
    std::wstring Name;
  };

  void FillStateObject(StateObject& stateObject) const;
  void ImportCollection(const D3D12_EXISTING_COLLECTION_DESC& collectionDesc,
                        ObjectKey collectionKey,
                        StateObject& stateObject,
                        std::optional<LocalRootSignature>& unknownExportsSignature) const;
  ObjectKey ResolveStateObjectKey(ObjectKey key) const;

  std::unordered_map<ObjectKey, std::shared_ptr<const StateObject>> m_StateObjects;
  std::unordered_map<ObjectKey, ObjectKey> m_StateObjectsByInterface;
  std::map<ShaderIdentifier, std::vector<ShaderExport>> m_ExportsByIdentifier;
};

} // namespace DirectX
} // namespace gits
