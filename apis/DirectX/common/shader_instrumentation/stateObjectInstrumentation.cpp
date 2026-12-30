// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "stateObjectInstrumentation.h"
#include "shaderAccessInstrumentation.h"
#include "shaderReflection.h"
#include "to_string/toStr.h"
#include "log.h"

#include <array>
#include <cstring>
#include <map>
#include <sstream>

namespace gits {
namespace DirectX {

namespace {

constexpr unsigned IdentifierSize = D3D12_SHADER_IDENTIFIER_SIZE_IN_BYTES;
// Compared word by word, which is the order the shader expects the identifiers in
using Identifier = std::array<uint32_t, IdentifierSize / sizeof(uint32_t)>;

// Replaces the shader identifier a shader record starts with
const char* const PatchShader = R"(
RWByteAddressBuffer g_ShaderTable : register(u0);
// Pairs of shader identifiers, sorted by the first one of a pair
ByteAddressBuffer g_Identifiers : register(t0);

cbuffer ShaderTable : register(b0)
{
  uint g_RecordSize;
  uint g_RecordCount;
  uint g_IdentifierCount;
};

[numthreads(32, 1, 1)]
void main(uint3 id : SV_DispatchThreadID)
{
  if (id.x >= g_RecordCount) {
    return;
  }
  const uint record = id.x * g_RecordSize;
  uint identifier[8];
  uint i;
  for (i = 0; i < 8; ++i) {
    identifier[i] = g_ShaderTable.Load(record + i * 4);
  }
  int first = 0;
  int last = (int)g_IdentifierCount - 1;
  while (first <= last) {
    const int middle = first + (last - first) / 2;
    const uint pair = (uint)middle * 64;
    int order = 0;
    for (i = 0; i < 8 && order == 0; ++i) {
      const uint value = g_Identifiers.Load(pair + i * 4);
      if (identifier[i] != value) {
        order = identifier[i] > value ? 1 : -1;
      }
    }
    if (order == 0) {
      for (i = 0; i < 8; ++i) {
        g_ShaderTable.Store(record + i * 4, g_Identifiers.Load(pair + 32 + i * 4));
      }
      break;
    }
    if (order > 0) {
      first = middle + 1;
    } else {
      last = middle - 1;
    }
  }
}
)";

std::string HrToString(HRESULT hr) {
  std::ostringstream stream;
  stream << "0x" << std::hex << static_cast<unsigned>(hr);
  return stream.str();
}

std::string DescribeLibrary(const D3D12_DXIL_LIBRARY_DESC& library, ObjectKey stateObjectKey) {
  constexpr unsigned maxExports = 3;
  std::string text = "DXIL library of state object O" + std::to_string(stateObjectKey);
  if (!library.NumExports) {
    return text + " with all its exports";
  }
  text += " with exports ";
  for (unsigned i = 0; i < library.NumExports && i < maxExports; ++i) {
    if (i) {
      text += ", ";
    }
    text += toStr(library.pExports[i].Name);
  }
  if (library.NumExports > maxExports) {
    text += ", ...";
  }
  return text;
}

std::string CacheKey(ObjectKey key, const std::string& passConfig) {
  return std::to_string(key) + "_" + passConfig;
}

} // namespace

const StateObjectInstrumentation::StateObject& StateObjectInstrumentation::GetStateObject(
    ID3D12Device* device,
    const StateObjectTracker::StateObject& stateObject,
    const std::string& passConfig,
    const RootSignatures& rootSignatures) {
  const std::string cacheKey = CacheKey(stateObject.Key, passConfig);
  auto it = m_StateObjects.find(cacheKey);
  if (it != m_StateObjects.end()) {
    return it->second;
  }
  // In the order of creation, a state object after the ones it depends on
  std::vector<const StateObjectTracker::StateObject*> created;
  stateObject.Visit(
      [&](const StateObjectTracker::StateObject& node) {
        auto [entry, inserted] = m_StateObjects.try_emplace(CacheKey(node.Key, passConfig));
        if (!inserted) {
          return false;
        }
        entry->second.Key = node.Key;
        if (!node.Desc || !node.Desc->Value || node.HasUnknownDependencies) {
          entry->second.Error = "state object O" + std::to_string(node.Key) +
                                " or a state object it depends on is not known";
          return false;
        }
        return true;
      },
      [&](const StateObjectTracker::StateObject& node) { created.push_back(&node); });
  if (!created.empty()) {
    // Takes as long as the creation of the state objects themselves
    LOG_INFO << "ShaderInstrumentation: creating state object O" << stateObject.Key
             << " with instrumented shaders, " << created.size()
             << " state objects including the ones it depends on";
  }
  for (const StateObjectTracker::StateObject* node : created) {
    StateObject& result = m_StateObjects.at(CacheKey(node->Key, passConfig));
    Create(device, *node, passConfig, rootSignatures, result);
    if (!result.Error.empty()) {
      result.Object.Reset();
    }
  }
  return m_StateObjects.at(cacheKey);
}

void StateObjectInstrumentation::DestroyStateObject(ObjectKey key) {
  std::erase_if(m_StateObjects, [key](const auto& entry) { return entry.second.Key == key; });
}

void StateObjectInstrumentation::Create(ID3D12Device* device,
                                        const StateObjectTracker::StateObject& stateObject,
                                        const std::string& passConfig,
                                        const RootSignatures& rootSignatures,
                                        StateObject& result) {
  const std::string name = "state object O" + std::to_string(stateObject.Key);
  const D3D12_STATE_OBJECT_DESC* desc = stateObject.Desc->Value;

  auto addDependency = [&result](const StateObject& dependency) {
    if (!dependency.Object) {
      result.Error = dependency.Error.empty()
                         ? "cyclic dependency on state object O" + std::to_string(dependency.Key)
                         : dependency.Error;
      return false;
    }
    result.Notes.insert(result.Notes.end(), dependency.Notes.begin(), dependency.Notes.end());
    result.InstrumentedLibraries += dependency.InstrumentedLibraries;
    return true;
  };

  ID3D12StateObject* grownFrom{};
  if (stateObject.GrownFrom) {
    const StateObject& dependency =
        m_StateObjects.at(CacheKey(stateObject.GrownFrom->Key, passConfig));
    if (!addDependency(dependency)) {
      return;
    }
    grownFrom = dependency.Object.Get();
  }

  const std::map<unsigned, ObjectKey>& keys = stateObject.Desc->InterfaceKeysBySubobject;
  auto getKey = [&keys](unsigned index) {
    auto it = keys.find(index);
    return it != keys.end() ? it->second : ObjectKey{};
  };

  // Subobjects that change are replaced, the other ones keep referring to the description of
  // the state object. The replacements are not reallocated, as subobjects point to them.
  const unsigned count = desc->NumSubobjects;
  std::vector<D3D12_STATE_SUBOBJECT> subobjects(desc->pSubobjects, desc->pSubobjects + count);
  std::vector<D3D12_GLOBAL_ROOT_SIGNATURE> globalRootSignatures;
  std::vector<D3D12_LOCAL_ROOT_SIGNATURE> localRootSignatures;
  std::vector<D3D12_EXISTING_COLLECTION_DESC> collections;
  std::vector<D3D12_DXIL_LIBRARY_DESC> libraries;
  std::vector<D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION> associations;
  globalRootSignatures.reserve(count);
  localRootSignatures.reserve(count);
  collections.reserve(count);
  libraries.reserve(count);
  associations.reserve(count);

  size_t collectionIndex = 0;
  for (unsigned i = 0; i < count; ++i) {
    const D3D12_STATE_SUBOBJECT& subobject = desc->pSubobjects[i];
    switch (subobject.Type) {
    case D3D12_STATE_SUBOBJECT_TYPE_GLOBAL_ROOT_SIGNATURE: {
      const ObjectKey key = getKey(i);
      if (!key) {
        break;
      }
      ID3D12RootSignature* rootSignature = rootSignatures.GetGlobal(key, result.Error);
      if (!rootSignature) {
        return;
      }
      globalRootSignatures.push_back(D3D12_GLOBAL_ROOT_SIGNATURE{rootSignature});
      subobjects[i].pDesc = &globalRootSignatures.back();
    } break;
    case D3D12_STATE_SUBOBJECT_TYPE_LOCAL_ROOT_SIGNATURE: {
      const ObjectKey key = getKey(i);
      if (!key) {
        break;
      }
      ID3D12RootSignature* rootSignature = rootSignatures.GetLocal(key);
      if (!rootSignature) {
        result.Error =
            "local root signature O" + std::to_string(key) + " of " + name + " is not known";
        return;
      }
      localRootSignatures.push_back(D3D12_LOCAL_ROOT_SIGNATURE{rootSignature});
      subobjects[i].pDesc = &localRootSignatures.back();
    } break;
    case D3D12_STATE_SUBOBJECT_TYPE_EXISTING_COLLECTION: {
      // The tracked collections are in the order of their subobjects
      if (collectionIndex >= stateObject.Collections.size()) {
        result.Error = "a collection of " + name + " is not known";
        return;
      }
      const auto& tracked = stateObject.Collections[collectionIndex++];
      const StateObject& dependency = m_StateObjects.at(CacheKey(tracked->Key, passConfig));
      if (!addDependency(dependency)) {
        return;
      }
      D3D12_EXISTING_COLLECTION_DESC collection =
          *static_cast<const D3D12_EXISTING_COLLECTION_DESC*>(subobject.pDesc);
      collection.pExistingCollection = dependency.Object.Get();
      collections.push_back(collection);
      subobjects[i].pDesc = &collections.back();
    } break;
    case D3D12_STATE_SUBOBJECT_TYPE_DXIL_LIBRARY: {
      D3D12_DXIL_LIBRARY_DESC library =
          *static_cast<const D3D12_DXIL_LIBRARY_DESC*>(subobject.pDesc);
      // Shaders that access nothing need no instrumentation
      std::shared_ptr<const ShaderBindings> declared = ReflectLibraryBindings(library.DXILLibrary);
      if (declared && declared->Valid && declared->Bindings.empty() &&
          !declared->ResourceHeapIndexing && !declared->SamplerHeapIndexing) {
        break;
      }
      // Instrumented shaders are cached, so the bytecode outlives the creation
      std::shared_ptr<const InstrumentedShader> shader =
          InstrumentLibraryShaderAccesses(library.DXILLibrary, passConfig);
      if (shader && !shader->Bytecode.empty()) {
        library.DXILLibrary.pShaderBytecode = shader->Bytecode.data();
        library.DXILLibrary.BytecodeLength = shader->Bytecode.size();
        ++result.InstrumentedLibraries;
      } else {
        result.Notes.push_back(DescribeLibrary(library, stateObject.Key) + " not instrumented - " +
                               (shader ? shader->Error : "shader is not available"));
      }
      libraries.push_back(library);
      subobjects[i].pDesc = &libraries.back();
    } break;
    case D3D12_STATE_SUBOBJECT_TYPE_SUBOBJECT_TO_EXPORTS_ASSOCIATION: {
      D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION association =
          *static_cast<const D3D12_SUBOBJECT_TO_EXPORTS_ASSOCIATION*>(subobject.pDesc);
      const D3D12_STATE_SUBOBJECT* associated = association.pSubobjectToAssociate;
      if (associated < desc->pSubobjects || associated >= desc->pSubobjects + count) {
        result.Error = "a subobject association of " + name + " is not valid";
        return;
      }
      association.pSubobjectToAssociate = &subobjects[associated - desc->pSubobjects];
      associations.push_back(association);
      subobjects[i].pDesc = &associations.back();
    } break;
    default:
      break;
    }
  }

  D3D12_STATE_OBJECT_DESC instrumentedDesc{};
  instrumentedDesc.Type = desc->Type;
  instrumentedDesc.NumSubobjects = count;
  instrumentedDesc.pSubobjects = subobjects.data();
  HRESULT hr = E_NOINTERFACE;
  if (grownFrom) {
    Microsoft::WRL::ComPtr<ID3D12Device7> device7;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device7)))) {
      hr = device7->AddToStateObject(&instrumentedDesc, grownFrom, IID_PPV_ARGS(&result.Object));
    }
  } else {
    Microsoft::WRL::ComPtr<ID3D12Device5> device5;
    if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(&device5)))) {
      hr = device5->CreateStateObject(&instrumentedDesc, IID_PPV_ARGS(&result.Object));
    }
  }
  if (FAILED(hr)) {
    result.Error = "creation of " + name + " with instrumented shaders failed " + HrToString(hr);
  }
}

bool StateObjectInstrumentation::InitializePatching(ID3D12Device* device, std::string& error) {
  if (m_PatchPipelineState) {
    return true;
  }
  if (m_PatchError.empty()) {
    D3D12_ROOT_PARAMETER parameters[3]{};
    parameters[0].ParameterType = D3D12_ROOT_PARAMETER_TYPE_UAV;
    parameters[1].ParameterType = D3D12_ROOT_PARAMETER_TYPE_SRV;
    parameters[2].ParameterType = D3D12_ROOT_PARAMETER_TYPE_32BIT_CONSTANTS;
    parameters[2].Constants.Num32BitValues = 3;
    D3D12_ROOT_SIGNATURE_DESC rootSignatureDesc{};
    rootSignatureDesc.NumParameters = static_cast<UINT>(std::size(parameters));
    rootSignatureDesc.pParameters = parameters;

    Microsoft::WRL::ComPtr<ID3DBlob> blob;
    Microsoft::WRL::ComPtr<ID3DBlob> errors;
    std::vector<uint8_t> bytecode;
    HRESULT hr = D3D12SerializeRootSignature(&rootSignatureDesc, D3D_ROOT_SIGNATURE_VERSION_1,
                                             &blob, &errors);
    if (SUCCEEDED(hr)) {
      hr = device->CreateRootSignature(0, blob->GetBufferPointer(), blob->GetBufferSize(),
                                       IID_PPV_ARGS(&m_PatchRootSignature));
    }
    if (FAILED(hr)) {
      m_PatchError =
          "creation of the root signature for patching shader tables failed " + HrToString(hr);
    } else if (CompileInstrumentationShader(PatchShader, bytecode, m_PatchError)) {
      D3D12_COMPUTE_PIPELINE_STATE_DESC pipelineStateDesc{};
      pipelineStateDesc.pRootSignature = m_PatchRootSignature.Get();
      pipelineStateDesc.CS.pShaderBytecode = bytecode.data();
      pipelineStateDesc.CS.BytecodeLength = bytecode.size();
      hr = device->CreateComputePipelineState(&pipelineStateDesc,
                                              IID_PPV_ARGS(&m_PatchPipelineState));
      if (FAILED(hr)) {
        m_PatchPipelineState.Reset();
        m_PatchError =
            "creation of the pipeline state for patching shader tables failed " + HrToString(hr);
      }
    }
  }
  error = m_PatchError;
  return m_PatchError.empty();
}

bool StateObjectInstrumentation::PatchShaderTables(
    ID3D12GraphicsCommandList* commandList,
    ID3D12Device* device,
    ID3D12StateObject* original,
    ID3D12StateObject* instrumented,
    const std::vector<std::wstring>& exportNames,
    const D3D12_DISPATCH_RAYS_DESC& desc,
    std::vector<Microsoft::WRL::ComPtr<IUnknown>>& keepAlive,
    std::string& error) {
  Microsoft::WRL::ComPtr<ID3D12StateObjectProperties> originalProperties;
  Microsoft::WRL::ComPtr<ID3D12StateObjectProperties> instrumentedProperties;
  if (FAILED(original->QueryInterface(IID_PPV_ARGS(&originalProperties))) ||
      FAILED(instrumented->QueryInterface(IID_PPV_ARGS(&instrumentedProperties)))) {
    error = "properties of the state object are not available";
    return false;
  }

  std::map<Identifier, Identifier> identifiers;
  for (const std::wstring& name : exportNames) {
    const void* originalIdentifier = originalProperties->GetShaderIdentifier(name.c_str());
    if (!originalIdentifier) {
      // An export of another state object
      continue;
    }
    const void* instrumentedIdentifier = instrumentedProperties->GetShaderIdentifier(name.c_str());
    if (!instrumentedIdentifier) {
      error = "export " + toStr(name.c_str()) +
              " is missing in the state object with instrumented shaders";
      return false;
    }
    Identifier key{};
    Identifier value{};
    std::memcpy(key.data(), originalIdentifier, IdentifierSize);
    std::memcpy(value.data(), instrumentedIdentifier, IdentifierSize);
    identifiers[key] = value;
  }
  if (identifiers.empty()) {
    error = "shader identifiers of the state object are not known";
    return false;
  }
  if (!InitializePatching(device, error)) {
    return false;
  }

  std::vector<uint32_t> pairs;
  pairs.reserve(identifiers.size() * 2 * std::tuple_size<Identifier>::value);
  for (const auto& [key, value] : identifiers) {
    pairs.insert(pairs.end(), key.begin(), key.end());
    pairs.insert(pairs.end(), value.begin(), value.end());
  }
  D3D12_HEAP_PROPERTIES heapProperties{};
  heapProperties.Type = D3D12_HEAP_TYPE_UPLOAD;
  heapProperties.CreationNodeMask = 1;
  heapProperties.VisibleNodeMask = 1;
  D3D12_RESOURCE_DESC bufferDesc{};
  bufferDesc.Dimension = D3D12_RESOURCE_DIMENSION_BUFFER;
  bufferDesc.Width = pairs.size() * sizeof(uint32_t);
  bufferDesc.Height = 1;
  bufferDesc.DepthOrArraySize = 1;
  bufferDesc.MipLevels = 1;
  bufferDesc.SampleDesc.Count = 1;
  bufferDesc.Layout = D3D12_TEXTURE_LAYOUT_ROW_MAJOR;
  Microsoft::WRL::ComPtr<ID3D12Resource> buffer;
  void* data{};
  HRESULT hr = device->CreateCommittedResource(&heapProperties, D3D12_HEAP_FLAG_NONE, &bufferDesc,
                                               D3D12_RESOURCE_STATE_GENERIC_READ, nullptr,
                                               IID_PPV_ARGS(&buffer));
  if (SUCCEEDED(hr)) {
    hr = buffer->Map(0, nullptr, &data);
  }
  if (FAILED(hr)) {
    error = "creation of the buffer of shader identifiers failed " + HrToString(hr);
    return false;
  }
  std::memcpy(data, pairs.data(), pairs.size() * sizeof(uint32_t));
  buffer->Unmap(0, nullptr);

  struct Table {
    D3D12_GPU_VIRTUAL_ADDRESS Start{};
    UINT64 Size{};
    UINT64 Stride{};
  };
  const Table tables[] = {
      {desc.RayGenerationShaderRecord.StartAddress, desc.RayGenerationShaderRecord.SizeInBytes,
       desc.RayGenerationShaderRecord.SizeInBytes},
      {desc.MissShaderTable.StartAddress, desc.MissShaderTable.SizeInBytes,
       desc.MissShaderTable.StrideInBytes},
      {desc.HitGroupTable.StartAddress, desc.HitGroupTable.SizeInBytes,
       desc.HitGroupTable.StrideInBytes},
      {desc.CallableShaderTable.StartAddress, desc.CallableShaderTable.SizeInBytes,
       desc.CallableShaderTable.StrideInBytes}};

  // The shader tables are written by the patching done for the replay before and read by the
  // command after
  D3D12_RESOURCE_BARRIER barrier{};
  barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
  commandList->ResourceBarrier(1, &barrier);
  commandList->SetComputeRootSignature(m_PatchRootSignature.Get());
  commandList->SetPipelineState(m_PatchPipelineState.Get());
  commandList->SetComputeRootShaderResourceView(1, buffer->GetGPUVirtualAddress());
  for (const Table& table : tables) {
    const UINT64 stride = table.Stride ? table.Stride : table.Size;
    if (!table.Start || !table.Size || stride < IdentifierSize) {
      continue;
    }
    const UINT64 recordCount = table.Size / stride;
    const UINT constants[] = {static_cast<UINT>(stride), static_cast<UINT>(recordCount),
                              static_cast<UINT>(identifiers.size())};
    commandList->SetComputeRootUnorderedAccessView(0, table.Start);
    commandList->SetComputeRoot32BitConstants(2, static_cast<UINT>(std::size(constants)), constants,
                                              0);
    commandList->Dispatch(static_cast<UINT>((recordCount + 31) / 32), 1, 1);
  }
  commandList->ResourceBarrier(1, &barrier);

  keepAlive.push_back(buffer);
  return true;
}

} // namespace DirectX
} // namespace gits
