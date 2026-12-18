// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "stateObjectTracker.h"

#include <algorithm>
#include <cstring>

namespace gits {
namespace DirectX {

namespace {

using LocalRootSignature = StateObjectTracker::LocalRootSignature;

constexpr LocalRootSignature UNKNOWN_LOCAL_ROOT_SIGNATURE{ObjectKey{}, false};

// For exports that must share one local root signature: differing ones mean it is unknown
void MergeLocalRootSignature(std::optional<LocalRootSignature>& merged,
                             const LocalRootSignature& signature) {
  merged = !merged || *merged == signature ? signature : UNKNOWN_LOCAL_ROOT_SIGNATURE;
}

} // namespace

LocalRootSignature StateObjectTracker::StateObject::GetLocalRootSignature(
    const std::wstring& exportName) const {
  auto it = LocalRootSignaturesByExport.find(exportName);
  return it != LocalRootSignaturesByExport.end() ? it->second : DefaultLocalRootSignature;
}

void StateObjectTracker::StateObject::Visit(
    const std::function<void(const StateObject&)>& visitor) const {
  std::unordered_set<const StateObject*> visited;
  Visit(
      [&](const StateObject& stateObject) {
        if (!visited.insert(&stateObject).second) {
          return false;
        }
        visitor(stateObject);
        return true;
      },
      [](const StateObject&) {});
}

void StateObjectTracker::StateObject::Visit(
    const std::function<bool(const StateObject&)>& enter,
    const std::function<void(const StateObject&)>& leave) const {
  struct Step {
    const StateObject* Object{};
    bool Leaving{};
  };
  std::vector<Step> steps{{this, false}};
  while (!steps.empty()) {
    const Step step = steps.back();
    steps.pop_back();
    if (step.Leaving) {
      leave(*step.Object);
      continue;
    }
    if (!enter(*step.Object)) {
      continue;
    }
    steps.push_back({step.Object, true});
    // Pushed in reverse so they are visited in their original order
    for (auto it = step.Object->Collections.rbegin(); it != step.Object->Collections.rend(); ++it) {
      steps.push_back({it->get(), false});
    }
    if (step.Object->GrownFrom) {
      steps.push_back({step.Object->GrownFrom.get(), false});
    }
  }
}

bool StateObjectTracker::StateObject::GetLibraries(
    std::vector<D3D12_SHADER_BYTECODE>& libraries) const {
  bool complete = true;
  Visit([&](const StateObject& stateObject) {
    complete &= !stateObject.HasUnknownDependencies;
    const D3D12_STATE_OBJECT_DESC* desc = stateObject.Desc ? stateObject.Desc->Value : nullptr;
    if (!desc) {
      complete = false;
      return;
    }
    for (unsigned i = 0; i < desc->NumSubobjects; ++i) {
      const D3D12_STATE_SUBOBJECT& subobject = desc->pSubobjects[i];
      if (subobject.Type == D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY) {
        libraries.push_back(
            static_cast<const D3D12_DXIL_LIBRARY_DESC*>(subobject.pDesc)->DXILLibrary);
      }
    }
  });
  return complete;
}

void StateObjectTracker::CreateStateObject(ID3D12Device5CreateStateObjectCommand& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppStateObject.Key) {
    return;
  }
  auto stateObject = std::make_shared<StateObject>();
  stateObject->Key = c.m_ppStateObject.Key;
  stateObject->Desc = std::make_unique<D3D12_STATE_OBJECT_DESC_Argument>(c.m_pDesc);
  FillStateObject(*stateObject);
  m_StateObjects[stateObject->Key] = std::move(stateObject);
}

void StateObjectTracker::AddToStateObject(ID3D12Device7AddToStateObjectCommand& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppNewStateObject.Key) {
    return;
  }
  auto stateObject = std::make_shared<StateObject>();
  stateObject->Key = c.m_ppNewStateObject.Key;
  stateObject->Desc = std::make_unique<D3D12_STATE_OBJECT_DESC_Argument>(c.m_pAddition);
  stateObject->GrownFromKey = ResolveStateObjectKey(c.m_pStateObjectToGrowFrom.Key);
  stateObject->GrownFrom = GetStateObject(c.m_pStateObjectToGrowFrom.Key);
  if (stateObject->GrownFrom) {
    stateObject->LocalRootSignaturesByExport = stateObject->GrownFrom->LocalRootSignaturesByExport;
    stateObject->DefaultLocalRootSignature = stateObject->GrownFrom->DefaultLocalRootSignature;
    stateObject->HasUnknownExports = stateObject->GrownFrom->HasUnknownExports;
  } else {
    stateObject->HasUnknownDependencies = true;
    stateObject->DefaultLocalRootSignature = UNKNOWN_LOCAL_ROOT_SIGNATURE;
    stateObject->HasUnknownExports = true;
  }
  FillStateObject(*stateObject);
  m_StateObjects[stateObject->Key] = std::move(stateObject);
}

void StateObjectTracker::QueryInterface(IUnknownQueryInterfaceCommand& c) {
  if (c.m_Result.Value != S_OK || !c.m_ppvObject.Key) {
    return;
  }
  // Each interface of a state object has its own key, e.g. ID3D12StateObjectProperties used for
  // GetShaderIdentifier
  ObjectKey stateObjectKey = ResolveStateObjectKey(c.m_Object.Key);
  if (c.m_ppvObject.Key != stateObjectKey && m_StateObjects.contains(stateObjectKey)) {
    m_StateObjectsByInterface[c.m_ppvObject.Key] = stateObjectKey;
  }
}

void StateObjectTracker::GetShaderIdentifier(
    ID3D12StateObjectPropertiesGetShaderIdentifierCommand& c) {
  if (!c.m_Result.Value || !c.m_pExportName.Value) {
    return;
  }
  ShaderIdentifier identifier;
  std::memcpy(identifier.data(), c.m_Result.Value, identifier.size());
  if (identifier == ShaderIdentifier{}) {
    return;
  }
  ObjectKey stateObjectKey = ResolveStateObjectKey(c.m_Object.Key);
  std::vector<ShaderExport>& exports = m_ExportsByIdentifier[identifier];
  bool known = std::any_of(exports.begin(), exports.end(), [&](const ShaderExport& shaderExport) {
    return shaderExport.StateObjectKey == stateObjectKey &&
           shaderExport.Name == c.m_pExportName.Value;
  });
  if (!known) {
    exports.push_back(ShaderExport{stateObjectKey, c.m_pExportName.Value});
  }
}

void StateObjectTracker::DestroyInterface(ObjectKey key) {
  // State objects in use are kept alive by the states and state objects referencing them
  ObjectKey stateObjectKey = ResolveStateObjectKey(key);
  if (m_StateObjects.erase(stateObjectKey)) {
    std::erase_if(m_StateObjectsByInterface,
                  [stateObjectKey](const auto& alias) { return alias.second == stateObjectKey; });
  } else {
    m_StateObjectsByInterface.erase(key);
  }
}

std::shared_ptr<const StateObjectTracker::StateObject> StateObjectTracker::GetStateObject(
    ObjectKey key) const {
  auto it = m_StateObjects.find(ResolveStateObjectKey(key));
  return it != m_StateObjects.end() ? it->second : nullptr;
}

std::optional<std::wstring> StateObjectTracker::GetExportName(
    const ShaderIdentifier& identifier,
    const std::unordered_set<ObjectKey>& preferredStateObjects) const {
  auto it = m_ExportsByIdentifier.find(identifier);
  if (it == m_ExportsByIdentifier.end() || it->second.empty()) {
    return std::nullopt;
  }
  for (const ShaderExport& shaderExport : it->second) {
    if (preferredStateObjects.contains(shaderExport.StateObjectKey)) {
      return shaderExport.Name;
    }
  }
  return it->second.front().Name;
}

std::vector<std::wstring> StateObjectTracker::GetExportNames() const {
  std::unordered_set<std::wstring> names;
  for (const auto& [identifier, exports] : m_ExportsByIdentifier) {
    for (const ShaderExport& shaderExport : exports) {
      names.insert(shaderExport.Name);
    }
  }
  return {names.begin(), names.end()};
}

ObjectKey StateObjectTracker::ResolveStateObjectKey(ObjectKey key) const {
  auto it = m_StateObjectsByInterface.find(key);
  return it != m_StateObjectsByInterface.end() ? it->second : key;
}

void StateObjectTracker::FillStateObject(StateObject& stateObject) const {
  const D3D12_STATE_OBJECT_DESC_Argument& stateObjectDesc = *stateObject.Desc;
  const D3D12_STATE_OBJECT_DESC* desc = stateObjectDesc.Value;
  if (!desc) {
    return;
  }
  auto getSubobjectKey = [&stateObjectDesc](unsigned index) {
    auto it = stateObjectDesc.InterfaceKeysBySubobject.find(index);
    return it != stateObjectDesc.InterfaceKeysBySubobject.end() ? it->second : ObjectKey{};
  };

  std::unordered_map<const D3D12_STATE_SUBOBJECT*, LocalRootSignature> localRootSignatures;
  std::unordered_set<const D3D12_STATE_SUBOBJECT*> associatedSubobjects;
  for (unsigned i = 0; i < desc->NumSubobjects; ++i) {
    const D3D12_STATE_SUBOBJECT& subobject = desc->pSubobjects[i];
    if (subobject.Type == D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE) {
      localRootSignatures[&subobject] = LocalRootSignature{getSubobjectKey(i), true};
    } else if (subobject.Type == D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION) {
      associatedSubobjects.insert(
          static_cast<const D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION*>(subobject.pDesc)
              ->pSubobjectToAssociate);
    }
  }

  // An unassociated local root signature is an implicit default, ambiguous if there are several
  LocalRootSignature defaultSignature = stateObject.DefaultLocalRootSignature;
  unsigned implicitDefaultCount = 0;
  for (const auto& [subobject, signature] : localRootSignatures) {
    if (!associatedSubobjects.contains(subobject)) {
      defaultSignature = implicitDefaultCount == 0 ? signature : UNKNOWN_LOCAL_ROOT_SIGNATURE;
      ++implicitDefaultCount;
    }
  }

  // Export names point into the description and are copied only when stored in the state object
  std::vector<LPCWSTR> exports;
  std::vector<LPCWSTR> dxilAssociatedExports;
  std::unordered_map<std::wstring, std::vector<LPCWSTR>> hitGroupsByShader;
  std::optional<LocalRootSignature> unknownExportsSignature;
  if (stateObject.HasUnknownExports) {
    unknownExportsSignature = stateObject.DefaultLocalRootSignature;
  }
  bool hasLocalUnknownExports = false;
  bool hasExplicitDefault = false;
  bool hasDxilDefault = false;

  for (unsigned i = 0; i < desc->NumSubobjects; ++i) {
    const D3D12_STATE_SUBOBJECT& subobject = desc->pSubobjects[i];
    switch (subobject.Type) {
    case D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY: {
      const auto& library = *static_cast<const D3D12_DXIL_LIBRARY_DESC*>(subobject.pDesc);
      hasLocalUnknownExports |= library.NumExports == 0;
      for (unsigned j = 0; j < library.NumExports; ++j) {
        exports.push_back(library.pExports[j].Name);
      }
    } break;
    case D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP: {
      const auto& hitGroup = *static_cast<const D3D12_HIT_GROUP_DESC*>(subobject.pDesc);
      exports.push_back(hitGroup.HitGroupExport);
      for (LPCWSTR shader : {hitGroup.AnyHitShaderImport, hitGroup.ClosestHitShaderImport,
                             hitGroup.IntersectionShaderImport}) {
        if (shader) {
          hitGroupsByShader[shader].push_back(hitGroup.HitGroupExport);
        }
      }
    } break;
    case D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION: {
      const auto& association =
          *static_cast<const D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION*>(subobject.pDesc);
      auto it = localRootSignatures.find(association.pSubobjectToAssociate);
      if (it == localRootSignatures.end()) {
        break;
      }
      if (association.NumExports == 0) {
        defaultSignature = it->second;
        hasExplicitDefault = true;
      }
      for (unsigned j = 0; j < association.NumExports; ++j) {
        stateObject.LocalRootSignaturesByExport[association.pExports[j]] = it->second;
      }
    } break;
    case D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION: {
      // May associate a local root signature declared in a DXIL library
      const auto& association =
          *static_cast<const D3D12_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION*>(subobject.pDesc);
      hasDxilDefault |= association.NumExports == 0;
      dxilAssociatedExports.insert(dxilAssociatedExports.end(), association.pExports,
                                   association.pExports + association.NumExports);
    } break;
    case D3D12_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION:
      ImportCollection(*static_cast<const D3D12_EXISTING_COLLECTION_DESC*>(subobject.pDesc),
                       getSubobjectKey(i), stateObject, unknownExportsSignature);
      break;
    default:
      break;
    }
  }

  // An export can have only one local root signature, so a DXIL association is ignored for
  // exports associated with one from the description
  for (LPCWSTR name : dxilAssociatedExports) {
    stateObject.LocalRootSignaturesByExport.emplace(name, UNKNOWN_LOCAL_ROOT_SIGNATURE);
  }
  if (hasDxilDefault && !hasExplicitDefault) {
    defaultSignature = UNKNOWN_LOCAL_ROOT_SIGNATURE;
  }

  // Hit groups without an explicit association use the local root signature of their shaders
  std::unordered_map<std::wstring, std::optional<LocalRootSignature>> hitGroupSignatures;
  for (const auto& [name, signature] : stateObject.LocalRootSignaturesByExport) {
    auto it = hitGroupsByShader.find(name);
    if (it != hitGroupsByShader.end()) {
      for (LPCWSTR hitGroup : it->second) {
        MergeLocalRootSignature(hitGroupSignatures[hitGroup], signature);
      }
    }
  }
  for (const auto& [hitGroup, signature] : hitGroupSignatures) {
    stateObject.LocalRootSignaturesByExport.emplace(hitGroup, *signature);
  }

  // Store the default per export, so it does not apply to other exports when this state object
  // is used as a collection
  for (LPCWSTR name : exports) {
    stateObject.LocalRootSignaturesByExport.emplace(name, defaultSignature);
  }
  if (hasLocalUnknownExports) {
    MergeLocalRootSignature(unknownExportsSignature, defaultSignature);
  }
  stateObject.HasUnknownExports = unknownExportsSignature.has_value();
  stateObject.DefaultLocalRootSignature = unknownExportsSignature.value_or(defaultSignature);
}

void StateObjectTracker::ImportCollection(
    const D3D12_EXISTING_COLLECTION_DESC& collectionDesc,
    ObjectKey collectionKey,
    StateObject& stateObject,
    std::optional<LocalRootSignature>& unknownExportsSignature) const {
  std::shared_ptr<const StateObject> collection = GetStateObject(collectionKey);
  if (collection) {
    stateObject.Collections.push_back(collection);
  } else {
    stateObject.HasUnknownDependencies = true;
  }

  if (collectionDesc.NumExports == 0) {
    if (!collection) {
      MergeLocalRootSignature(unknownExportsSignature, UNKNOWN_LOCAL_ROOT_SIGNATURE);
      return;
    }
    stateObject.LocalRootSignaturesByExport.insert(collection->LocalRootSignaturesByExport.begin(),
                                                   collection->LocalRootSignaturesByExport.end());
    if (collection->HasUnknownExports) {
      MergeLocalRootSignature(unknownExportsSignature, collection->DefaultLocalRootSignature);
    }
    return;
  }

  for (unsigned i = 0; i < collectionDesc.NumExports; ++i) {
    const D3D12_EXPORT_DESC& exportDesc = collectionDesc.pExports[i];
    LPCWSTR sourceName = exportDesc.ExportToRename ? exportDesc.ExportToRename : exportDesc.Name;
    stateObject.LocalRootSignaturesByExport.emplace(
        exportDesc.Name,
        collection ? collection->GetLocalRootSignature(sourceName) : UNKNOWN_LOCAL_ROOT_SIGNATURE);
  }
}

} // namespace DirectX
} // namespace gits
