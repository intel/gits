// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "stateObjectDump.h"
#include "shaderDump.h"
#include "to_string/toStr.h"
#include "to_string/enumToStrAuto.h"

#include <functional>

namespace gits {
namespace DirectX {

namespace {

void DumpExports(std::ofstream& stream, const D3D12_EXPORT_DESC* exports, unsigned exportCount) {
  for (unsigned i = 0; i < exportCount; ++i) {
    stream << "\t\tExport[" << i << "] " << toStr(exports[i].Name);
    if (exports[i].ExportToRename) {
      stream << " ExportToRename " << toStr(exports[i].ExportToRename);
    }
    if (exports[i].Flags) {
      stream << " " << toStr(exports[i].Flags);
    }
    stream << "\n";
  }
}

void DumpExportNames(std::ofstream& stream, const LPCWSTR* exports, unsigned exportCount) {
  for (unsigned i = 0; i < exportCount; ++i) {
    stream << "\t\tExport[" << i << "] " << toStr(exports[i]) << "\n";
  }
}

void DumpSubobject(std::ofstream& stream,
                   const D3D12_STATE_OBJECT_DESC_Argument& stateObjectDesc,
                   unsigned index) {
  const D3D12_STATE_OBJECT_DESC& desc = *stateObjectDesc.Value;
  const D3D12_STATE_SUBOBJECT& subobject = desc.pSubobjects[index];
  auto getSubobjectKey = [&stateObjectDesc, index]() {
    auto it = stateObjectDesc.InterfaceKeysBySubobject.find(index);
    return it != stateObjectDesc.InterfaceKeysBySubobject.end() ? it->second : ObjectKey{};
  };

  stream << "\tSubobject[" << index << "] " << toStr(subobject.Type) << "\n";
  switch (subobject.Type) {
  case D3D12_STATE_SUBOBJECT_TYPE_STATE_OBJECT_CONFIG:
    stream << "\t\tFlags "
           << toStr(static_cast<const D3D12_STATE_OBJECT_CONFIG*>(subobject.pDesc)->Flags) << "\n";
    break;
  case D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE:
  case D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE:
    stream << "\t\tRootSignature O" << getSubobjectKey() << "\n";
    break;
  case D3D12_STATE_SUBOBJECT_TYPE_NODE_MASK:
    stream << "\t\tNodeMask 0x" << std::hex
           << static_cast<const D3D12_NODE_MASK*>(subobject.pDesc)->NodeMask << std::dec << "\n";
    break;
  case D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY: {
    const auto& library = *static_cast<const D3D12_DXIL_LIBRARY_DESC*>(subobject.pDesc);
    DumpShader(stream, "DXILLibrary", library.DXILLibrary, "\t\t");
    DumpExports(stream, library.pExports, library.NumExports);
  } break;
  case D3D12_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION: {
    const auto& collection = *static_cast<const D3D12_EXISTING_COLLECTION_DESC*>(subobject.pDesc);
    stream << "\t\tExistingCollection O" << getSubobjectKey() << "\n";
    DumpExports(stream, collection.pExports, collection.NumExports);
  } break;
  case D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION: {
    const auto& association =
        *static_cast<const D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION*>(subobject.pDesc);
    const D3D12_STATE_SUBOBJECT* begin = desc.pSubobjects;
    const D3D12_STATE_SUBOBJECT* end = begin + desc.NumSubobjects;
    const D3D12_STATE_SUBOBJECT* associated = association.pSubobjectToAssociate;
    if (std::greater_equal<>{}(associated, begin) && std::less<>{}(associated, end)) {
      stream << "\t\tSubobjectToAssociate Subobject[" << associated - begin << "]\n";
    }
    DumpExportNames(stream, association.pExports, association.NumExports);
  } break;
  case D3D12_STATE_SUBOBJECT_TYPE_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION: {
    const auto& association =
        *static_cast<const D3D12_DXIL_SUBOBJECT_TO_EXPORTS_ASSOCIATION*>(subobject.pDesc);
    stream << "\t\tSubobjectToAssociate " << toStr(association.SubobjectToAssociate) << "\n";
    DumpExportNames(stream, association.pExports, association.NumExports);
  } break;
  case D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_SHADER_CONFIG: {
    const auto& config = *static_cast<const D3D12_RAYTRACING_SHADER_CONFIG*>(subobject.pDesc);
    stream << "\t\tMaxPayloadSizeInBytes " << config.MaxPayloadSizeInBytes << "\n";
    stream << "\t\tMaxAttributeSizeInBytes " << config.MaxAttributeSizeInBytes << "\n";
  } break;
  case D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG:
    stream << "\t\tMaxTraceRecursionDepth "
           << static_cast<const D3D12_RAYTRACING_PIPELINE_CONFIG*>(subobject.pDesc)
                  ->MaxTraceRecursionDepth
           << "\n";
    break;
  case D3D12_STATE_SUBOBJECT_TYPE_RAYTRACING_PIPELINE_CONFIG1: {
    const auto& config = *static_cast<const D3D12_RAYTRACING_PIPELINE_CONFIG1*>(subobject.pDesc);
    stream << "\t\tMaxTraceRecursionDepth " << config.MaxTraceRecursionDepth << "\n";
    stream << "\t\tFlags " << toStr(config.Flags) << "\n";
  } break;
  case D3D12_STATE_SUBOBJECT_TYPE_HIT_GROUP: {
    const auto& hitGroup = *static_cast<const D3D12_HIT_GROUP_DESC*>(subobject.pDesc);
    stream << "\t\tHitGroupExport " << toStr(hitGroup.HitGroupExport) << "\n";
    stream << "\t\tType " << toStr(hitGroup.Type) << "\n";
    if (hitGroup.AnyHitShaderImport) {
      stream << "\t\tAnyHitShaderImport " << toStr(hitGroup.AnyHitShaderImport) << "\n";
    }
    if (hitGroup.ClosestHitShaderImport) {
      stream << "\t\tClosestHitShaderImport " << toStr(hitGroup.ClosestHitShaderImport) << "\n";
    }
    if (hitGroup.IntersectionShaderImport) {
      stream << "\t\tIntersectionShaderImport " << toStr(hitGroup.IntersectionShaderImport) << "\n";
    }
  } break;
  default:
    break;
  }
}

void DumpStateObjectDesc(std::ofstream& stream,
                         const StateObjectTracker::StateObject& stateObject) {
  stream << "StateObject O" << stateObject.Key << "\n";
  const D3D12_STATE_OBJECT_DESC* desc = stateObject.Desc ? stateObject.Desc->Value : nullptr;
  if (!desc) {
    stream << "\tDescription not available\n";
    return;
  }
  stream << "\tType " << toStr(desc->Type) << "\n";
  if (stateObject.GrownFromKey) {
    stream << "\tGrownFrom O" << stateObject.GrownFromKey << "\n";
  }
  for (unsigned i = 0; i < desc->NumSubobjects; ++i) {
    DumpSubobject(stream, *stateObject.Desc, i);
  }
}

} // namespace

void DumpStateObject(std::ofstream& stream, const StateObjectTracker::StateObject& stateObject) {
  bool first = true;
  stateObject.Visit([&](const StateObjectTracker::StateObject& visited) {
    if (!first) {
      stream << "\n";
    }
    first = false;
    DumpStateObjectDesc(stream, visited);
  });
}

} // namespace DirectX
} // namespace gits
