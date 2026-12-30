// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "shaderAccessInstrumentation.h"
#include "dxbcShaderConversion.h"
#include "log.h"

#include <wrl/client.h>
#include <dxcapi.h>
#include <d3d12shader.h>

#include <algorithm>
#include <cstring>
#include <mutex>
#include <string_view>
#include <unordered_map>

namespace gits {
namespace DirectX {

namespace {

// Layout of the buffer written by the instrumentation pass:
// - a slot of three values (read, write, counter) per register, the slot 0 collects the accesses
//   out of the recorded registers
// - a record of two values per descriptor indexed directly in a descriptor heap, the first one
//   for writes and the second one for the other accesses. The record 0 of a heap collects the
//   accesses out of the heap.
constexpr unsigned ValuesPerSlot = 3;
constexpr unsigned ValuesPerRecord = 2;
constexpr unsigned ValueSize = sizeof(uint32_t);

// Values packed into a 32-bit value of the packed content of the buffer
constexpr unsigned PackedSlotValues = 32 / ShaderAccessPackedSlotValueBits;
constexpr unsigned PackedRecordValues = 32 / ShaderAccessPackedRecordValueBits;
static_assert(((ShaderAccessRecordUseMask << 1) | 1) < (1u << ShaderAccessPackedRecordValueBits));

// A value of a record tells how the shader uses the descriptor
enum class RecordUse : uint32_t {
  None,
  Sampler,
  UnorderedAccessRead,
  UnorderedAccessWrite,
  ConstantBuffer,
  ShaderResource
};

struct DxcInstances {
  Microsoft::WRL::ComPtr<IDxcUtils> Utils;
  Microsoft::WRL::ComPtr<IDxcOptimizer> Optimizer;
  Microsoft::WRL::ComPtr<IDxcAssembler> Assembler;
  Microsoft::WRL::ComPtr<IDxcValidator> Validator;
  Microsoft::WRL::ComPtr<IDxcCompiler3> Compiler;
};

// A DXBC shader converted to a DXIL container, which is not signed
struct ConvertedShader {
  // Empty if the conversion failed
  Microsoft::WRL::ComPtr<IDxcBlob> Container;
  std::string Error;
};

std::mutex g_Mutex;
DxcInstances g_Dxc;
bool g_DxcInitialized{};
bool g_DxcAvailable{};
std::unordered_map<std::string, std::shared_ptr<const InstrumentedShader>> g_Cache;
// By bytecode, as a shader is instrumented once per configuration of the instrumentation pass
std::unordered_map<std::string, ConvertedShader> g_ConvertedShaders;

HRESULT CreateDxcInstance(REFCLSID clsid, REFIID iid, void** instance) {
  // dxcompiler.dll is delay loaded, guard against missing dll
  __try {
    return DxcCreateInstance(clsid, iid, instance);
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return E_FAIL;
  }
}

DxcInstances* GetDxc() {
  if (!g_DxcInitialized) {
    g_DxcInitialized = true;
    g_DxcAvailable =
        SUCCEEDED(CreateDxcInstance(CLSID_DxcUtils, IID_PPV_ARGS(&g_Dxc.Utils))) &&
        SUCCEEDED(CreateDxcInstance(CLSID_DxcOptimizer, IID_PPV_ARGS(&g_Dxc.Optimizer))) &&
        SUCCEEDED(CreateDxcInstance(CLSID_DxcAssembler, IID_PPV_ARGS(&g_Dxc.Assembler))) &&
        SUCCEEDED(CreateDxcInstance(CLSID_DxcValidator, IID_PPV_ARGS(&g_Dxc.Validator))) &&
        SUCCEEDED(CreateDxcInstance(CLSID_DxcCompiler, IID_PPV_ARGS(&g_Dxc.Compiler)));
    if (!g_DxcAvailable) {
      LOG_ERROR << "ShaderInstrumentation: Failed to create DXC instances for shader "
                   "instrumentation";
      g_Dxc = DxcInstances{};
    }
  }
  return g_DxcAvailable ? &g_Dxc : nullptr;
}

std::string ToSingleLine(IDxcBlob* text) {
  if (!text || !text->GetBufferSize()) {
    return {};
  }
  std::string line(static_cast<const char*>(text->GetBufferPointer()), text->GetBufferSize());
  while (!line.empty() && (line.back() == '\0' || line.back() == '\n' || line.back() == '\r')) {
    line.pop_back();
  }
  std::replace(line.begin(), line.end(), '\n', ' ');
  std::replace(line.begin(), line.end(), '\r', ' ');
  return line;
}

std::string GetErrors(IDxcOperationResult* result) {
  Microsoft::WRL::ComPtr<IDxcBlobEncoding> errors;
  if (!result || FAILED(result->GetErrorBuffer(&errors))) {
    return {};
  }
  return ToSingleLine(errors.Get());
}

std::string GetBytecodeKey(const D3D12_SHADER_BYTECODE& bytecode) {
  std::string_view data(static_cast<const char*>(bytecode.pShaderBytecode),
                        bytecode.BytecodeLength);
  return std::to_string(std::hash<std::string_view>{}(data)) + "_" +
         std::to_string(bytecode.BytecodeLength);
}

bool HasContainerPart(const D3D12_SHADER_BYTECODE& bytecode, const char* fourCC) {
  // Container: fourcc, digest, version, size, part count and the offsets of the parts. A part
  // starts with its fourcc and size.
  constexpr size_t partCountOffset = 28;
  constexpr size_t partOffsetsOffset = 32;
  const uint8_t* data = static_cast<const uint8_t*>(bytecode.pShaderBytecode);
  const size_t size = bytecode.BytecodeLength;
  if (!data || size < partOffsetsOffset || std::memcmp(data, "DXBC", 4) != 0) {
    return false;
  }
  uint32_t partCount{};
  std::memcpy(&partCount, data + partCountOffset, sizeof(partCount));
  for (uint32_t i = 0; i < partCount; ++i) {
    const size_t entry = partOffsetsOffset + static_cast<size_t>(i) * sizeof(uint32_t);
    if (entry + sizeof(uint32_t) > size) {
      return false;
    }
    uint32_t partOffset{};
    std::memcpy(&partOffset, data + entry, sizeof(partOffset));
    if (static_cast<size_t>(partOffset) + 4 > size) {
      return false;
    }
    if (std::memcmp(data + partOffset, fourCC, 4) == 0) {
      return true;
    }
  }
  return false;
}

// The instrumentation pass adds its buffer to a root signature embedded in the shader, in a
// register space the validator rejects as reserved. The embedded root signature is not needed,
// as the pipeline state with instrumented shaders is created with a root signature object.
bool RemoveEmbeddedRootSignature(Microsoft::WRL::ComPtr<IDxcBlob>& container, std::string& error) {
  // The builder holds the container it loads, so it is not shared between shaders
  Microsoft::WRL::ComPtr<IDxcContainerBuilder> builder;
  Microsoft::WRL::ComPtr<IDxcOperationResult> result;
  Microsoft::WRL::ComPtr<IDxcBlob> stripped;
  HRESULT status = E_FAIL;
  if (FAILED(CreateDxcInstance(CLSID_DxcContainerBuilder, IID_PPV_ARGS(&builder))) || !builder ||
      FAILED(builder->Load(container.Get())) ||
      FAILED(builder->RemovePart(DXC_PART_ROOT_SIGNATURE)) ||
      FAILED(builder->SerializeContainer(&result)) || !result ||
      FAILED(result->GetStatus(&status)) || FAILED(status) ||
      FAILED(result->GetResult(&stripped)) || !stripped) {
    error =
        "removal of the root signature embedded in the shader failed " + GetErrors(result.Get());
    return false;
  }
  container = stripped;
  return true;
}

// The instrumentation pass crashes on a resource access of a function that is not a shader,
// which a library has if such a function is not inlined into its shaders.
bool CanInstrumentLibrary(DxcInstances& dxc,
                          const D3D12_SHADER_BYTECODE& bytecode,
                          std::string& error) {
  DxcBuffer buffer{};
  buffer.Ptr = bytecode.pShaderBytecode;
  buffer.Size = bytecode.BytecodeLength;
  buffer.Encoding = 0;
  Microsoft::WRL::ComPtr<ID3D12LibraryReflection> reflection;
  D3D12_LIBRARY_DESC desc{};
  if (FAILED(dxc.Utils->CreateReflection(&buffer, IID_PPV_ARGS(&reflection))) || !reflection ||
      FAILED(reflection->GetDesc(&desc))) {
    error = "reflection of the DXIL library failed";
    return false;
  }
  for (unsigned i = 0; i < desc.FunctionCount; ++i) {
    ID3D12FunctionReflection* function = reflection->GetFunctionByIndex(i);
    D3D12_FUNCTION_DESC functionDesc{};
    if (!function || FAILED(function->GetDesc(&functionDesc))) {
      error = "reflection of the DXIL library failed";
      return false;
    }
    if (D3D12_SHVER_GET_TYPE(functionDesc.Version) != D3D12_SHVER_LIBRARY) {
      continue;
    }
    const UINT64 heapIndexing = D3D_SHADER_REQUIRES_RESOURCE_DESCRIPTOR_HEAP_INDEXING |
                                D3D_SHADER_REQUIRES_SAMPLER_DESCRIPTOR_HEAP_INDEXING;
    if (functionDesc.BoundResources || (functionDesc.RequiredFeatureFlags & heapIndexing)) {
      error = "function " + std::string(functionDesc.Name ? functionDesc.Name : "") +
              " that is not a shader accesses resources";
      return false;
    }
  }
  return true;
}

const ConvertedShader& GetConvertedShader(DxcInstances& dxc,
                                          const D3D12_SHADER_BYTECODE& bytecode) {
  const std::string key = GetBytecodeKey(bytecode);
  auto it = g_ConvertedShaders.find(key);
  if (it == g_ConvertedShaders.end()) {
    it = g_ConvertedShaders.emplace(key, ConvertedShader{}).first;
    DxbcShaderConversionTools tools{};
    tools.Utils = dxc.Utils.Get();
    tools.Compiler = dxc.Compiler.Get();
    tools.Assembler = dxc.Assembler.Get();
    tools.Validator = dxc.Validator.Get();
    ConvertDxbcShaderToDxil(tools, bytecode, it->second.Container, it->second.Error);
  }
  return it->second;
}

// passConfig - configuration of the instrumentation pass, empty to only convert a DXBC shader
// to DXIL
std::shared_ptr<const InstrumentedShader> Instrument(const D3D12_SHADER_BYTECODE& bytecode,
                                                     const std::string& passConfig,
                                                     bool library) {
  auto shader = std::make_shared<InstrumentedShader>();
  const bool dxbc = IsDxbcShader(bytecode);
  if (passConfig.empty() ? !dxbc : (!dxbc && !IsDxilShader(bytecode))) {
    shader->Error = passConfig.empty() ? "not a DXBC shader" : "not a DXIL or DXBC shader";
    return shader;
  }
  DxcInstances* dxc = GetDxc();
  if (!dxc) {
    shader->Error = "DXC is not available";
    return shader;
  }
  if (library && !CanInstrumentLibrary(*dxc, bytecode, shader->Error)) {
    return shader;
  }

  Microsoft::WRL::ComPtr<IDxcBlob> input;
  if (dxbc) {
    const ConvertedShader& converted = GetConvertedShader(*dxc, bytecode);
    if (!converted.Container) {
      shader->Error = converted.Error;
      return shader;
    }
    input = converted.Container;
  } else {
    Microsoft::WRL::ComPtr<IDxcBlobEncoding> source;
    if (FAILED(dxc->Utils->CreateBlob(bytecode.pShaderBytecode,
                                      static_cast<UINT32>(bytecode.BytecodeLength), DXC_CP_ACP,
                                      &source))) {
      shader->Error = "creation of the shader blob failed";
      return shader;
    }
    input = source;
    // A library has no root signature part
    if (!library && HasContainerPart(bytecode, "RTS0") &&
        !RemoveEmbeddedRootSignature(input, shader->Error)) {
      return shader;
    }
  }

  std::vector<LPCWSTR> options{L"-opt-mod-passes"};
  // The pass does not update the shader flags for the buffer it adds, they are collected again
  // by finalizing the module. The converter does not set the flags DXIL has for what a shader
  // uses either.
  const std::wstring pass = L"-hlsl-dxil-pix-shader-access-instrumentation,config=" +
                            std::wstring(passConfig.begin(), passConfig.end());
  if (!passConfig.empty()) {
    options.push_back(pass.c_str());
  }
  options.push_back(L"-hlsl-dxilfinalize");
  options.push_back(L"-hlsl-dxilemit");
  const std::string name = passConfig.empty() ? "shader converted from DXBC"
                           : dxbc             ? "instrumented shader converted from DXBC"
                                              : "instrumented shader";
  Microsoft::WRL::ComPtr<IDxcBlob> module;
  Microsoft::WRL::ComPtr<IDxcBlobEncoding> passOutput;
  HRESULT hr = dxc->Optimizer->RunOptimizer(
      input.Get(), options.data(), static_cast<UINT32>(options.size()), &module, &passOutput);
  if (FAILED(hr) || !module) {
    shader->Error = (passConfig.empty() ? "cleanup of the " + name + " failed "
                                        : "instrumentation pass failed ") +
                    ToSingleLine(passOutput.Get());
    return shader;
  }

  Microsoft::WRL::ComPtr<IDxcOperationResult> assembleResult;
  HRESULT status = E_FAIL;
  hr = dxc->Assembler->AssembleToContainer(module.Get(), &assembleResult);
  if (FAILED(hr) || !assembleResult || FAILED(assembleResult->GetStatus(&status)) ||
      FAILED(status)) {
    shader->Error = "assembling of the " + name + " failed " + GetErrors(assembleResult.Get());
    return shader;
  }
  Microsoft::WRL::ComPtr<IDxcBlob> container;
  if (FAILED(assembleResult->GetResult(&container)) || !container) {
    shader->Error = "assembling of the " + name + " failed";
    return shader;
  }

  // Signs the container in place
  Microsoft::WRL::ComPtr<IDxcOperationResult> validateResult;
  status = E_FAIL;
  hr = dxc->Validator->Validate(container.Get(), DxcValidatorFlags_InPlaceEdit, &validateResult);
  if (FAILED(hr) || !validateResult || FAILED(validateResult->GetStatus(&status)) ||
      FAILED(status)) {
    shader->Error = "validation of the " + name + " failed " + GetErrors(validateResult.Get());
    return shader;
  }

  const uint8_t* bytes = static_cast<const uint8_t*>(container->GetBufferPointer());
  shader->Bytecode.assign(bytes, bytes + container->GetBufferSize());
  return shader;
}

char GetRegisterTypeCode(D3D12_DESCRIPTOR_RANGE_TYPE type) {
  switch (type) {
  case D3D12_DESCRIPTOR_RANGE_TYPE_CBV:
    return 'C';
  case D3D12_DESCRIPTOR_RANGE_TYPE_UAV:
    return 'U';
  case D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER:
    return 'M';
  default:
    return 'S';
  }
}

// Number of the 32-bit values the values are packed into
unsigned GetPackedCount(unsigned values, unsigned packedValues) {
  return (values + packedValues - 1) / packedValues;
}

// Packed content of the buffer written by the instrumentation pass
struct PackedValues {
  const std::vector<uint32_t>& Data;
  // Number of the values of the slots, which the values of the records follow
  size_t SlotValues{};

  // Returns what is kept of a value of the buffer: 0 if it is not set, otherwise the lowest bit
  // set and, for a value of a record, the use of the descriptor above it
  uint32_t Get(size_t index) const {
    size_t packedIndex = index / PackedSlotValues;
    unsigned shift = static_cast<unsigned>(index % PackedSlotValues);
    unsigned bits = ShaderAccessPackedSlotValueBits;
    if (index >= SlotValues) {
      const size_t recordValue = index - SlotValues;
      packedIndex = GetPackedCount(static_cast<unsigned>(SlotValues), PackedSlotValues) +
                    recordValue / PackedRecordValues;
      shift = static_cast<unsigned>(recordValue % PackedRecordValues);
      bits = ShaderAccessPackedRecordValueBits;
    }
    if (packedIndex >= Data.size()) {
      return 0;
    }
    return (Data[packedIndex] >> (shift * bits)) & ((1u << bits) - 1);
  }
};

ShaderAccess ReadSlot(const PackedValues& values, unsigned slot, unsigned stage) {
  ShaderAccess access{};
  const size_t index = static_cast<size_t>(slot) * ValuesPerSlot;
  access.Read = values.Get(index) != 0;
  access.Write = values.Get(index + 1) != 0;
  access.Counter = values.Get(index + 2) != 0;
  if (access) {
    access.Stages = 1u << stage;
  }
  return access;
}

// value - what is kept of a value of a record
void DecodeRecordValue(uint32_t value, bool write, ShaderAccess& access) {
  if (!value) {
    return;
  }
  const RecordUse use = static_cast<RecordUse>(value >> 1);
  switch (use) {
  case RecordUse::Sampler:
    access.UsedAs |= 1u << D3D12_DESCRIPTOR_RANGE_TYPE_SAMPLER;
    break;
  case RecordUse::UnorderedAccessRead:
  case RecordUse::UnorderedAccessWrite:
    access.UsedAs |= 1u << D3D12_DESCRIPTOR_RANGE_TYPE_UAV;
    break;
  case RecordUse::ConstantBuffer:
    access.UsedAs |= 1u << D3D12_DESCRIPTOR_RANGE_TYPE_CBV;
    break;
  case RecordUse::ShaderResource:
    access.UsedAs |= 1u << D3D12_DESCRIPTOR_RANGE_TYPE_SRV;
    break;
  default:
    break;
  }
  if (write) {
    access.Write = true;
  } else if (use == RecordUse::UnorderedAccessWrite) {
    // An update of the counter is recorded as a write among the other accesses
    access.Counter = true;
  } else {
    access.Read = true;
  }
}

ShaderAccess ReadRecord(const PackedValues& values,
                        unsigned heapOffset,
                        unsigned record,
                        unsigned stage) {
  ShaderAccess access{};
  const size_t index = heapOffset / ValueSize + static_cast<size_t>(record) * ValuesPerRecord;
  DecodeRecordValue(values.Get(index), true, access);
  DecodeRecordValue(values.Get(index + 1), false, access);
  if (access) {
    access.Stages = 1u << stage;
  }
  return access;
}

// The record of the accesses out of a heap holds no use of a descriptor
bool IsRecordSet(const PackedValues& values, unsigned heapOffset, unsigned record) {
  const size_t index = heapOffset / ValueSize + static_cast<size_t>(record) * ValuesPerRecord;
  return values.Get(index) != 0 || values.Get(index + 1) != 0;
}

const ShaderAccesses::RegisterRange* FindRange(const ShaderAccesses::Stage& stage,
                                               D3D12_DESCRIPTOR_RANGE_TYPE type,
                                               unsigned space) {
  for (const ShaderAccesses::RegisterRange& range : stage.Ranges) {
    if (range.Type == type && range.Space == space) {
      return &range;
    }
  }
  return nullptr;
}

} // namespace

void ShaderAccess::Merge(const ShaderAccess& access) {
  Read |= access.Read;
  Write |= access.Write;
  Counter |= access.Counter;
  Stages |= access.Stages;
  UsedAs |= access.UsedAs;
}

std::string ShaderAccesses::GetPassConfig(unsigned stage) const {
  const Stage& info = Stages[stage];
  std::string config;
  for (const RegisterRange& range : info.Ranges) {
    config += GetRegisterTypeCode(range.Type);
    config += std::to_string(range.Space) + ":" + std::to_string(range.StartSlot) + ":" +
              std::to_string(range.NumRegisters) + "i" + std::to_string(range.NumRegisters) + ";";
  }
  // Ends the registers, then the records of the resource heap and of the sampler heap follow
  config +=
      "." + std::to_string(info.ResourceHeapOffset) + ";" + std::to_string(info.SamplerHeapOffset) +
      ";" +
      std::to_string(info.SamplerHeapOffset + info.SamplerHeapRecords * ShaderAccessRecordSize);
  return config;
}

unsigned ShaderAccesses::GetPackedSize() const {
  const unsigned slotValues = SlotsSize / ValueSize;
  const unsigned recordValues = (BufferSize - SlotsSize) / ValueSize;
  return (GetPackedCount(slotValues, PackedSlotValues) +
          GetPackedCount(recordValues, PackedRecordValues)) *
         ValueSize;
}

void ShaderAccesses::SetData(std::vector<uint32_t> data) {
  Data = std::move(data);
  Ready = true;
}

unsigned ShaderAccesses::GetStages(D3D12_SHADER_VISIBILITY visibility) const {
  unsigned stages{};
  if (Compute) {
    // Compute ignores the visibility of root parameters
    return Stages[D3D12_SHADER_VISIBILITY_ALL].Present ? 1u : 0u;
  }
  for (unsigned stage = 1; stage < Stages.size(); ++stage) {
    if (Stages[stage].Present &&
        (visibility == D3D12_SHADER_VISIBILITY_ALL || visibility == stage)) {
      stages |= 1u << stage;
    }
  }
  return stages;
}

unsigned ShaderAccesses::GetTrackedStages() const {
  unsigned stages{};
  for (unsigned stage = 0; stage < Stages.size(); ++stage) {
    if (Stages[stage].Present && Stages[stage].Instrumented) {
      stages |= 1u << stage;
    }
  }
  return stages;
}

unsigned ShaderAccesses::GetUntrackedStages(D3D12_SHADER_VISIBILITY visibility) const {
  unsigned stages{};
  const unsigned visible = GetStages(visibility);
  for (unsigned stage = 0; stage < Stages.size(); ++stage) {
    if ((visible & (1u << stage)) && (!Stages[stage].Instrumented || Stages[stage].Partial)) {
      stages |= 1u << stage;
    }
  }
  return stages;
}

ShaderAccess ShaderAccesses::GetAccess(D3D12_SHADER_VISIBILITY visibility,
                                       D3D12_DESCRIPTOR_RANGE_TYPE type,
                                       unsigned space,
                                       unsigned shaderRegister) const {
  ShaderAccess access{};
  const PackedValues values{Data, SlotsSize / ValueSize};
  const unsigned stages = GetStages(visibility) & GetTrackedStages();
  for (unsigned stage = 0; stage < Stages.size(); ++stage) {
    if (!(stages & (1u << stage))) {
      continue;
    }
    const RegisterRange* range = FindRange(Stages[stage], type, space);
    if (range && shaderRegister < range->NumRegisters) {
      access.Merge(ReadSlot(values, range->StartSlot + shaderRegister, stage));
    }
  }
  return access;
}

std::map<unsigned, ShaderAccess> ShaderAccesses::GetAccesses(D3D12_SHADER_VISIBILITY visibility,
                                                             D3D12_DESCRIPTOR_RANGE_TYPE type,
                                                             unsigned space,
                                                             unsigned firstRegister) const {
  std::map<unsigned, ShaderAccess> accesses;
  const PackedValues values{Data, SlotsSize / ValueSize};
  const unsigned stages = GetStages(visibility) & GetTrackedStages();
  for (unsigned stage = 0; stage < Stages.size(); ++stage) {
    if (!(stages & (1u << stage))) {
      continue;
    }
    const RegisterRange* range = FindRange(Stages[stage], type, space);
    if (!range) {
      continue;
    }
    for (unsigned shaderRegister = firstRegister; shaderRegister < range->NumRegisters;
         ++shaderRegister) {
      ShaderAccess access = ReadSlot(values, range->StartSlot + shaderRegister, stage);
      if (access) {
        accesses[shaderRegister].Merge(access);
      }
    }
  }
  return accesses;
}

std::map<unsigned, ShaderAccess> ShaderAccesses::GetHeapAccesses(bool sampler) const {
  std::map<unsigned, ShaderAccess> accesses;
  const PackedValues values{Data, SlotsSize / ValueSize};
  for (unsigned stage = 0; stage < Stages.size(); ++stage) {
    const Stage& info = Stages[stage];
    if (!info.Present || !info.Instrumented) {
      continue;
    }
    const unsigned offset = sampler ? info.SamplerHeapOffset : info.ResourceHeapOffset;
    const unsigned records = sampler ? info.SamplerHeapRecords : info.ResourceHeapRecords;
    for (unsigned record = 1; record < records; ++record) {
      ShaderAccess access = ReadRecord(values, offset, record, stage);
      if (access) {
        accesses[record - 1].Merge(access);
      }
    }
  }
  return accesses;
}

unsigned ShaderAccesses::GetHeapIndexingStages(bool sampler) const {
  unsigned stages{};
  for (unsigned stage = 0; stage < Stages.size(); ++stage) {
    const Stage& info = Stages[stage];
    if (info.Present && (sampler ? info.SamplerHeapIndexing : info.ResourceHeapIndexing)) {
      stages |= 1u << stage;
    }
  }
  return stages;
}

unsigned ShaderAccesses::GetOutOfHeapStages(bool sampler) const {
  unsigned stages{};
  const PackedValues values{Data, SlotsSize / ValueSize};
  for (unsigned stage = 0; stage < Stages.size(); ++stage) {
    const Stage& info = Stages[stage];
    if (!info.Present || !info.Instrumented) {
      continue;
    }
    const unsigned offset = sampler ? info.SamplerHeapOffset : info.ResourceHeapOffset;
    const unsigned records = sampler ? info.SamplerHeapRecords : info.ResourceHeapRecords;
    if (records && IsRecordSet(values, offset, 0)) {
      stages |= 1u << stage;
    }
  }
  return stages;
}

bool ShaderAccesses::HasOutOfRangeRegisterAccess() const {
  return static_cast<bool>(ReadSlot(PackedValues{Data, SlotsSize / ValueSize}, 0, 0));
}

std::string ShaderAccesses::GetStageNames(unsigned stages) const {
  // indexed by D3D12_SHADER_VISIBILITY
  static const char* const stageNames[] = {"CS", "VS", "HS", "DS", "GS", "PS", "AS", "MS"};
  std::string names;
  for (unsigned stage = 0; stage < std::size(stageNames); ++stage) {
    if (stages & (1u << stage)) {
      if (!names.empty()) {
        names += ", ";
      }
      names += Raytracing && stage == D3D12_SHADER_VISIBILITY_ALL ? "RT" : stageNames[stage];
    }
  }
  return names;
}

std::string ShaderAccesses::GetUntrackedNames(unsigned stages) const {
  // Only some of the shaders of a state object may be instrumented
  return Raytracing ? "RT shaders that are not instrumented" : GetStageNames(stages);
}

std::string ShaderAccesses::ToString(const ShaderAccess& access, bool anyShaderRecord) const {
  std::string text = anyShaderRecord ? "accessed by some shader record:" : "accessed:";
  const char* separator = " ";
  for (const auto& [set, name] : {std::pair{access.Read, "read"}, std::pair{access.Write, "write"},
                                  std::pair{access.Counter, "counter"}}) {
    if (set) {
      text += separator;
      text += name;
      separator = ", ";
    }
  }
  separator = " as ";
  for (const auto& [type, name] : {std::pair{D3D12_DESCRIPTOR_RANGE_TYPE_CBV, "CBV"},
                                   std::pair{D3D12_DESCRIPTOR_RANGE_TYPE_SRV, "SRV"},
                                   std::pair{D3D12_DESCRIPTOR_RANGE_TYPE_UAV, "UAV"}}) {
    if (access.UsedAs & (1u << type)) {
      text += separator;
      text += name;
      separator = ", ";
    }
  }
  text += " (" + GetStageNames(access.Stages) + ")";
  return text;
}

bool IsDxilShader(const D3D12_SHADER_BYTECODE& bytecode) {
  return HasContainerPart(bytecode, "DXIL");
}

bool IsDxbcShader(const D3D12_SHADER_BYTECODE& bytecode) {
  return !IsDxilShader(bytecode) &&
         (HasContainerPart(bytecode, "SHEX") || HasContainerPart(bytecode, "SHDR"));
}

namespace {

std::shared_ptr<const InstrumentedShader> GetInstrumentedShader(
    const D3D12_SHADER_BYTECODE& bytecode, const std::string& passConfig, bool library) {
  if (!bytecode.pShaderBytecode || !bytecode.BytecodeLength) {
    return nullptr;
  }
  std::string key = (library ? "library_" : "") + GetBytecodeKey(bytecode) + "_" + passConfig;

  std::lock_guard<std::mutex> lock(g_Mutex);
  auto it = g_Cache.find(key);
  if (it != g_Cache.end()) {
    return it->second;
  }
  auto shader = Instrument(bytecode, passConfig, library);
  g_Cache[key] = shader;
  return shader;
}

} // namespace

std::shared_ptr<const InstrumentedShader> InstrumentShaderAccesses(
    const D3D12_SHADER_BYTECODE& bytecode, const std::string& passConfig) {
  return GetInstrumentedShader(bytecode, passConfig, false);
}

std::shared_ptr<const InstrumentedShader> InstrumentLibraryShaderAccesses(
    const D3D12_SHADER_BYTECODE& bytecode, const std::string& passConfig) {
  return GetInstrumentedShader(bytecode, passConfig, true);
}

std::shared_ptr<const InstrumentedShader> ConvertShaderToDxil(
    const D3D12_SHADER_BYTECODE& bytecode) {
  return GetInstrumentedShader(bytecode, {}, false);
}

bool CompileInstrumentationShader(const std::string& source,
                                  std::vector<uint8_t>& bytecode,
                                  std::string& error) {
  std::lock_guard<std::mutex> lock(g_Mutex);
  DxcInstances* dxc = GetDxc();
  if (!dxc) {
    error = "DXC is not available";
    return false;
  }
  DxcBuffer buffer{};
  buffer.Ptr = source.data();
  buffer.Size = source.size();
  buffer.Encoding = DXC_CP_UTF8;
  LPCWSTR arguments[] = {L"-E", L"main", L"-T", L"cs_6_0"};
  Microsoft::WRL::ComPtr<IDxcResult> result;
  HRESULT status = E_FAIL;
  HRESULT hr = dxc->Compiler->Compile(&buffer, arguments, static_cast<UINT32>(std::size(arguments)),
                                      nullptr, IID_PPV_ARGS(&result));
  Microsoft::WRL::ComPtr<IDxcBlob> object;
  if (FAILED(hr) || !result || FAILED(result->GetStatus(&status)) || FAILED(status) ||
      FAILED(result->GetOutput(DXC_OUT_OBJECT, IID_PPV_ARGS(&object), nullptr)) || !object ||
      !object->GetBufferSize()) {
    Microsoft::WRL::ComPtr<IDxcBlobUtf8> errors;
    if (result) {
      result->GetOutput(DXC_OUT_ERRORS, IID_PPV_ARGS(&errors), nullptr);
    }
    error = "compilation of a shader of the instrumentation failed " + ToSingleLine(errors.Get());
    return false;
  }
  const uint8_t* bytes = static_cast<const uint8_t*>(object->GetBufferPointer());
  bytecode.assign(bytes, bytes + object->GetBufferSize());
  return true;
}

void ReleaseShaderAccessInstrumentation() {
  std::lock_guard<std::mutex> lock(g_Mutex);
  g_Cache.clear();
  g_ConvertedShaders.clear();
  g_Dxc = DxcInstances{};
  g_DxcInitialized = false;
  g_DxcAvailable = false;
  ReleaseDxbcShaderConverter();
}

} // namespace DirectX
} // namespace gits
