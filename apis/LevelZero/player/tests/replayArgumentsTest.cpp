// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "allocationMapService.h"
#include "blockingCallService.h"
#include "commandCodersAuto.h"
#include "commandIdMapService.h"
#include "commandRunnerBase.h"
#include "externalHandleService.h"
#include "handleMapService.h"
#include "imageService.h"
#include "ipcHandleMapService.h"
#include "makePluginDriver.h"
#include "memoryUpdateRunner.h"
#include "replayArgumentResolver.h"
#include "replayArguments.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <typeindex>
#include <utility>
#include <vector>

// Tests that the arguments of commands captured as the recorder captures them come back as
// the driver takes them, that the objects a command returns take the keys of the stream, and
// that the memory of a stream maps to that of the replay, without a Level Zero driver.
// Handles and recorded addresses are made-up numbers; nothing reads through them.

namespace gits::levelzero {

namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

constexpr uintptr_t HANDLE_BASE = 0x10000;
constexpr uint64_t ADDRESS_OFFSET = 0x7000;
constexpr uint64_t MAPPED_BASE = 0x100000;

// The handle of a key is HANDLE_BASE plus the key, the address of an address is moved by
// ADDRESS_OFFSET, and so is a stored value from MAPPED_BASE on. The identifier of a mutable
// command is the key of the command list times COMMAND_LIST_FACTOR plus the identifier.
constexpr uint64_t COMMAND_LIST_FACTOR = 1000;

class TestResolver : public ArgumentResolver {
public:
  void* ResolveHandle(std::type_index type, GITSKey key) override {
    Types.push_back(type);
    return key == 0 ? nullptr : reinterpret_cast<void*>(HANDLE_BASE + key);
  }

  void* ResolveAddress(uint64_t address, size_t size) override {
    Addresses.push_back({address, size});
    return address == 0 ? nullptr
                        : reinterpret_cast<void*>(static_cast<uintptr_t>(address + ADDRESS_OFFSET));
  }

  uint64_t TranslateStoredAddress(uint64_t value) override {
    return value >= MAPPED_BASE ? value + ADDRESS_OFFSET : value;
  }

  uint64_t ResolveCommandId(uint64_t id) override {
    return CommandList() * COMMAND_LIST_FACTOR + id;
  }

  std::vector<std::type_index> Types;
  std::vector<std::pair<uint64_t, size_t>> Addresses;
};

template <typename F>
bool Throws(F function) {
  try {
    function();
  } catch (const std::runtime_error&) {
    return true;
  }
  return false;
}

void TestModuleDescriptor() {
  const uint8_t module[] = {1, 2, 3, 4, 5};
  ze_module_desc_t desc{ZE_STRUCTURE_TYPE_MODULE_DESC};
  desc.format = ZE_MODULE_FORMAT_IL_SPIRV;
  desc.inputSize = sizeof(module);
  desc.pInputModule = module;
  desc.pBuildFlags = "-g";
  Structure<ze_module_desc_t> arg(desc, CaptureScope::All);

  TestResolver resolver;
  ze_module_desc_t filled{};
  ResolveStructure(resolver, arg, filled);
  Check("module: stype", filled.stype == ZE_STRUCTURE_TYPE_MODULE_DESC);
  Check("module: no chain", filled.pNext == nullptr);
  Check("module: format", filled.format == ZE_MODULE_FORMAT_IL_SPIRV);
  Check("module: size", filled.inputSize == sizeof(module));
  Check("module: a copy of the module",
        filled.pInputModule != nullptr && filled.pInputModule != module &&
            std::memcmp(filled.pInputModule, module, sizeof(module)) == 0);
  Check("module: build flags",
        filled.pBuildFlags != nullptr && std::strcmp(filled.pBuildFlags, "-g") == 0);
  Check("module: no constants", filled.pConstants == nullptr);
  arg.m_pBuildFlags.Data.pop_back();
  Check("module: unterminated build flags",
        Throws([&] { ResolveStructure(resolver, arg, filled); }));

  ze_module_constants_t noConstants{};
  desc.pConstants = &noConstants;
  desc.pInputModule = nullptr;
  desc.inputSize = 0;
  desc.pBuildFlags = nullptr;
  const Structure<ze_module_desc_t> withConstants(desc, CaptureScope::All);
  ze_module_desc_t filledWithConstants{};
  ResolveStructure(resolver, withConstants, filledWithConstants);
  Check("module: constants without entries", filledWithConstants.pConstants != nullptr &&
                                                 filledWithConstants.pConstants->numConstants == 0);
  Check("module: no module", filledWithConstants.pInputModule == nullptr);
  Check("module: no build flags", filledWithConstants.pBuildFlags == nullptr);

  ModuleConstantsArgument constants;
  constants.HasValue = true;
  constants.Ids = {7, 3};
  const uint32_t integer = 5;
  const uint8_t boolean = 1;
  constants.Values = {ArrayArgument<uint8_t>(reinterpret_cast<const uint8_t*>(&integer), 4),
                      ArrayArgument<uint8_t>(&boolean, 1)};
  const ze_module_constants_t* resolved = nullptr;
  ResolveMember(resolver, resolved, constants);
  Check("module: constants", resolved != nullptr && resolved->numConstants == 2 &&
                                 resolved->pConstantIds[0] == 7 && resolved->pConstantIds[1] == 3 &&
                                 *static_cast<const uint32_t*>(resolved->pConstantValues[0]) == 5 &&
                                 *static_cast<const uint8_t*>(resolved->pConstantValues[1]) == 1);
}

void TestModuleProgram() {
  const uint8_t first[] = {1, 2, 3};
  const uint8_t second[] = {4, 5};
  const uint8_t* modules[] = {first, second};
  const size_t sizes[] = {sizeof(first), sizeof(second)};
  const char* flags[] = {"-g", nullptr};
  ze_module_program_exp_desc_t program{ZE_STRUCTURE_TYPE_MODULE_PROGRAM_EXP_DESC};
  program.count = 2;
  program.inputSizes = sizes;
  program.pInputModules = modules;
  program.pBuildFlags = flags;
  Structure<ze_module_program_exp_desc_t> arg(program, CaptureScope::All);
  arg.m_pConstants.HasValue = true;
  arg.m_pConstants.Modules.resize(2);
  arg.m_pConstants.Modules[1].HasValue = true;

  TestResolver resolver;
  ze_module_program_exp_desc_t filled{};
  ResolveStructure(resolver, arg, filled);
  Check("program: count and sizes", filled.count == 2 && filled.inputSizes != nullptr &&
                                        filled.inputSizes[0] == 3 && filled.inputSizes[1] == 2);
  Check("program: a copy of each module",
        filled.pInputModules != nullptr && filled.pInputModules[0] != first &&
            std::memcmp(filled.pInputModules[0], first, sizeof(first)) == 0 &&
            std::memcmp(filled.pInputModules[1], second, sizeof(second)) == 0);
  Check("program: the build flags of each module",
        filled.pBuildFlags != nullptr && std::strcmp(filled.pBuildFlags[0], "-g") == 0 &&
            filled.pBuildFlags[1] == nullptr);
  Check("program: the constants of each module",
        filled.pConstants != nullptr && filled.pConstants[0] == nullptr &&
            filled.pConstants[1] != nullptr && filled.pConstants[1]->numConstants == 0);

  program.pBuildFlags = nullptr;
  const Structure<ze_module_program_exp_desc_t> withoutFlags(program, CaptureScope::All);
  ze_module_program_exp_desc_t filledWithoutFlags{};
  ResolveStructure(resolver, withoutFlags, filledWithoutFlags);
  Check("program: no build flags, no constants",
        filledWithoutFlags.pBuildFlags == nullptr && filledWithoutFlags.pConstants == nullptr);

  arg.m_pBuildFlags.Value[1].HasValue = true;
  Check("program: a present string must contain at least its terminator",
        Throws([&] { ResolveStructure(resolver, arg, filled); }));
  arg.m_pBuildFlags.Value[1].Data = {'x'};
  Check("program: an unterminated second string",
        Throws([&] { ResolveStructure(resolver, arg, filled); }));
  arg.m_pBuildFlags.Value[1].Data = {'\0'};
  Check("program: an empty string is valid",
        !Throws([&] { ResolveStructure(resolver, arg, filled); }));
  arg.m_pBuildFlags.Value.pop_back();
  Check("program: too few build flags", Throws([&] { ResolveStructure(resolver, arg, filled); }));
}

// A SPIR-V module with the specialization constants 7 (a 32-bit integer) and 3 (a boolean).
std::vector<uint32_t> SpirvWithConstants() {
  return {0x07230203, 0x00010000, 0, 20, 0,          0x00040047, 10, 1, 7,
          0x00040047, 11,         1, 3,  0x00040015, 1,          32, 0, 0x00020014,
          2,          0x00040032, 1, 10, 5,          0x00030030, 2,  11};
}

ModuleConstantsArgument ConstantsOf(std::vector<uint32_t> ids, std::vector<size_t> valueSizes) {
  ModuleConstantsArgument constants;
  constants.HasValue = true;
  constants.Ids = std::move(ids);
  const std::vector<uint8_t> bytes(16, 1);
  for (const size_t size : valueSizes) {
    constants.Values.emplace_back(bytes.data(), size);
  }
  return constants;
}

void TestModuleConstantChecks() {
  const std::vector<uint32_t> spirv = SpirvWithConstants();
  const auto* bytes = reinterpret_cast<const uint8_t*>(spirv.data());
  const size_t size = spirv.size() * sizeof(uint32_t);

  ze_module_desc_t desc{ZE_STRUCTURE_TYPE_MODULE_DESC};
  desc.format = ZE_MODULE_FORMAT_IL_SPIRV;
  desc.inputSize = size;
  desc.pInputModule = bytes;
  ze_module_constants_t none{};
  desc.pConstants = &none;
  Structure<ze_module_desc_t> arg(desc, CaptureScope::All);
  TestResolver resolver;
  ze_module_desc_t filled{};
  const auto resolve = [&] { ResolveStructure(resolver, arg, filled); };

  arg.m_pConstants = ConstantsOf({7, 3}, {4, 1});
  Check("module constants: values of the sizes of their types", !Throws(resolve));
  arg.m_pConstants = ConstantsOf({7, 3}, {4});
  Check("module constants: fewer values than identifiers", Throws(resolve));
  arg.m_pConstants = ConstantsOf({7}, {8});
  Check("module constants: a value longer than its type", Throws(resolve));
  arg.m_pConstants = ConstantsOf({7}, {2});
  Check("module constants: a value shorter than its type", Throws(resolve));
  arg.m_pConstants = ConstantsOf({5}, {4});
  Check("module constants: an identifier the module does not have", Throws(resolve));
  arg.m_pConstants = ConstantsOf({7}, {4});
  arg.m_format.Value = ZE_MODULE_FORMAT_NATIVE;
  Check("module constants: a module that is not SPIR-V", Throws(resolve));
  arg.m_format.Value = ZE_MODULE_FORMAT_IL_SPIRV;

  const uint8_t second[] = {4, 5};
  const uint8_t* modules[] = {bytes, second};
  const size_t sizes[] = {size, sizeof(second)};
  ze_module_program_exp_desc_t program{ZE_STRUCTURE_TYPE_MODULE_PROGRAM_EXP_DESC};
  program.count = 2;
  program.inputSizes = sizes;
  program.pInputModules = modules;
  Structure<ze_module_program_exp_desc_t> programArg(program, CaptureScope::All);
  ze_module_program_exp_desc_t filledProgram{};
  const auto resolveProgram = [&] { ResolveStructure(resolver, programArg, filledProgram); };
  Check("program modules: as many as counted", !Throws(resolveProgram));

  programArg.m_pInputModules.Modules.pop_back();
  Check("program modules: fewer than counted", Throws(resolveProgram));
  programArg.m_pInputModules.Modules.emplace_back(second, sizeof(second));
  programArg.m_pInputModules.Modules[1].Data.push_back(6);
  Check("program modules: a module longer than its size", Throws(resolveProgram));
  programArg.m_pInputModules.Modules[1].Data.pop_back();
  programArg.m_pInputModules.Modules[0].Data.pop_back();
  Check("program modules: a module shorter than its size", Throws(resolveProgram));
  programArg.m_pInputModules.Modules[0].Data.push_back(0);

  programArg.m_pConstants.HasValue = true;
  programArg.m_pConstants.Modules = {ConstantsOf({7, 3}, {4, 1}), ConstantsOf({}, {})};
  Check("program constants: values of the sizes of their types", !Throws(resolveProgram));
  programArg.m_pConstants.Modules[0] = ConstantsOf({7}, {8});
  Check("program constants: a value longer than its type", Throws(resolveProgram));
  programArg.m_pConstants.Modules[0] = ConstantsOf({7, 3}, {4, 1});
  programArg.m_pConstants.Modules[1] = ConstantsOf({7}, {4});
  Check("program constants: constants of a module that has none", Throws(resolveProgram));
  programArg.m_pConstants.Modules[1] = ConstantsOf({}, {});
  programArg.m_pConstants.Modules.pop_back();
  Check("program constants: fewer entries than counted", Throws(resolveProgram));
}

void TestChain() {
  ze_external_memory_export_desc_t exportDesc{ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_EXPORT_DESC};
  exportDesc.flags = ZE_EXTERNAL_MEMORY_TYPE_FLAG_OPAQUE_WIN32;
  ze_relaxed_allocation_limits_exp_desc_t limits{
      ZE_STRUCTURE_TYPE_RELAXED_ALLOCATION_LIMITS_EXP_DESC, &exportDesc,
      ZE_RELAXED_ALLOCATION_LIMITS_EXP_FLAG_MAX_SIZE};
  ze_device_mem_alloc_desc_t desc{ZE_STRUCTURE_TYPE_DEVICE_MEM_ALLOC_DESC, &limits};
  desc.flags = ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_UNCACHED;
  desc.ordinal = 3;
  const StructArrayArgument<ze_device_mem_alloc_desc_t> arg(&desc, 1, CaptureScope::All);

  TestResolver resolver;
  const ze_device_mem_alloc_desc_t* filled = Resolve(resolver, arg);
  Check("chain: structure", filled != nullptr && filled != &desc);
  if (filled == nullptr) {
    return;
  }
  Check("chain: members", filled->flags == desc.flags && filled->ordinal == 3);
  const auto* filledLimits =
      static_cast<const ze_relaxed_allocation_limits_exp_desc_t*>(filled->pNext);
  Check("chain: first structure",
        filledLimits != nullptr && filledLimits != &limits &&
            filledLimits->stype == ZE_STRUCTURE_TYPE_RELAXED_ALLOCATION_LIMITS_EXP_DESC &&
            filledLimits->flags == ZE_RELAXED_ALLOCATION_LIMITS_EXP_FLAG_MAX_SIZE);
  if (filledLimits == nullptr) {
    return;
  }
  const auto* filledExport =
      static_cast<const ze_external_memory_export_desc_t*>(filledLimits->pNext);
  Check("chain: second structure",
        filledExport != nullptr && filledExport != &exportDesc &&
            filledExport->stype == ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_EXPORT_DESC &&
            filledExport->flags == ZE_EXTERNAL_MEMORY_TYPE_FLAG_OPAQUE_WIN32 &&
            filledExport->pNext == nullptr);
}

void TestHandlesAndAddresses() {
  ze_runtime_requirements_module_desc_t requirements{
      ZE_STRUCTURE_TYPE_RUNTIME_REQUIREMENTS_MODULE_DESC};
  Structure<ze_runtime_requirements_module_desc_t> arg(requirements, CaptureScope::All);
  arg.m_requirementsSrc.Key = 7;

  TestResolver resolver;
  ze_runtime_requirements_module_desc_t filled{};
  ResolveStructure(resolver, arg, filled);
  Check("handle: the handle of the key",
        filled.requirementsSrc == reinterpret_cast<ze_module_handle_t>(HANDLE_BASE + 7));
  Check("handle: of its type",
        resolver.Types.size() == 1 && resolver.Types[0] == typeid(ze_module_handle_t));

  ze_image_pitched_exp_desc_t pitched{ZE_STRUCTURE_TYPE_PITCHED_IMAGE_EXP_DESC};
  pitched.ptr = reinterpret_cast<void*>(uintptr_t{0x5000});
  ze_image_desc_t image{ZE_STRUCTURE_TYPE_IMAGE_DESC, &pitched};
  image.width = 64;
  const Structure<ze_image_desc_t> imageArg(image, CaptureScope::All);
  ze_image_desc_t filledImage{};
  ResolveStructure(resolver, imageArg, filledImage);
  const auto* filledPitched = static_cast<const ze_image_pitched_exp_desc_t*>(filledImage.pNext);
  Check("address: width", filledImage.width == 64);
  Check("address: moved",
        filledPitched != nullptr &&
            filledPitched->ptr == reinterpret_cast<void*>(uintptr_t{0x5000 + ADDRESS_OFFSET}));
}

void TestWrittenStructure() {
  ze_device_properties_t properties{ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES};
  std::strcpy(properties.name, "Recorded GPU");
  properties.uuid.id[0] = 0xAB;
  properties.numThreadsPerEU = 8;
  StructArrayArgument<ze_device_properties_t> arg(&properties, 1, CaptureScope::All);

  TestResolver resolver;
  ze_device_properties_t* filled = Resolve(resolver, arg);
  Check("written: copy", filled != nullptr && filled != &properties);
  if (filled == nullptr) {
    return;
  }
  Check("written: members", std::strcmp(filled->name, "Recorded GPU") == 0 &&
                                filled->uuid.id[0] == 0xAB && filled->numThreadsPerEU == 8);

  std::strcpy(filled->name, "Replay GPU");
  filled->numThreadsPerEU = 10;
  arg = StructArrayArgument<ze_device_properties_t>(filled, 1, CaptureScope::All);
  Check("written: what the driver wrote",
        arg.Value.size() == 1 && std::strcmp(arg.Value[0].m_name.Data.data(), "Replay GPU") == 0 &&
            arg.Value[0].m_numThreadsPerEU.Value == 10);
}

void TestArraysWithoutElements() {
  TestResolver resolver;
  const StructArrayArgument<ze_device_mem_alloc_desc_t> absent;
  Check("arrays: null", Resolve(resolver, absent) == nullptr);
  StructArrayArgument<ze_device_mem_alloc_desc_t> empty;
  empty.HasValue = true;
  Check("arrays: no elements, not null", Resolve(resolver, empty) != nullptr);
}

void TestInputRanges() {
  // The payload is complete, but the array has only one of the two handles the call reads.
  zeModuleDynamicLinkCommand recorded;
  recorded.m_numModules.Value = 2;
  recorded.m_phModules.HasValue = true;
  recorded.m_phModules.Key = {7};
  std::vector<char> bytes(GetSize(recorded));
  Encode(recorded, bytes.data());
  DecodeCursor cursor(bytes.data(), bytes.size());
  zeModuleDynamicLinkCommand decoded;
  Decode(cursor, decoded);
  auto checkModules = [&] {
    CheckInputRange("zeModuleDynamicLink.phModules", decoded.m_phModules,
                    decoded.m_numModules.Value);
  };
  Check("inputs: too few module keys", Throws(checkModules));
  decoded.m_phModules.Key.push_back(8);
  Check("inputs: one key per module", !Throws(checkModules));

  ArrayArgument<uint64_t> offsets;
  Check("inputs: optional offsets", !Throws([&] { CheckInputRange("pOffsets", offsets, 2); }));
  offsets.HasValue = true;
  Check("inputs: empty offsets", !Throws([&] { CheckInputRange("pOffsets", offsets, 0); }));
  Check("inputs: missing offsets", Throws([&] { CheckInputRange("pOffsets", offsets, 2); }));

  MemoryArrayArgument ranges;
  ranges.HasValue = true;
  ranges.Value = {0x1000};
  Check("inputs: too few addresses", Throws([&] { CheckInputRange("pRanges", ranges, 2); }));
}

void TestOutputs() {
  TestResolver resolver;
  void* slot = nullptr;
  Check("outputs: absent pointer", ResolveOutput(resolver, OutputPointerArgument{}) == nullptr);
  Check("outputs: storage even when no pointer was returned",
        ResolveOutput(resolver, OutputPointerArgument(&slot)) != nullptr);

  const uint32_t written = 2;
  ArrayArgument<uint32_t> count(&written, 1);
  Check("outputs: the count the driver wrote", Count(count) == 2);
  uint32_t* countPointer = ResolveOutput(resolver, count, 1);
  Check("outputs: a copy of the count",
        countPointer != nullptr && countPointer != count.Data.data() && *countPointer == 2);
  const ArrayArgument<uint32_t> empty(PresenceTag{}, &written);
  Check("outputs: present with zero capacity", ResolveOutput(resolver, empty, 0) != nullptr);
  Check("outputs: absent array", ResolveOutput(resolver, ArrayArgument<uint32_t>{}, 1) == nullptr);

  HandleArrayArgument<ze_device_handle_t> devices(PresenceTag{}, &written);
  devices.Key = {11, 12};
  ze_device_handle_t* devicePointer = ResolveOutput(resolver, devices, 3);
  Check("outputs: room for the capacity", devicePointer == devices.Value.data() &&
                                              devices.Value.size() == 3 &&
                                              devices.Value[2] == nullptr);
  HandleArrayArgument<ze_device_handle_t> absent;
  Check("outputs: null", ResolveOutput(resolver, absent, 3) == nullptr);

  constexpr auto MEMORY_PROPERTIES = ZE_STRUCTURE_TYPE_DEVICE_MEMORY_PROPERTIES;
  const StructArrayArgument<ze_device_memory_properties_t> noStructures(PresenceTag{}, &written);
  ze_device_memory_properties_t* structures =
      ResolveOutput(resolver, noStructures, 3, MEMORY_PROPERTIES);
  Check("outputs: structures of their type for the capacity",
        structures != nullptr && structures[2].stype == MEMORY_PROPERTIES &&
            structures[2].pNext == nullptr);
  ze_device_memory_properties_t read{};
  read.stype = ZE_STRUCTURE_TYPE_DEVICE_MEMORY_EXT_PROPERTIES;
  const StructArrayArgument<ze_device_memory_properties_t> someStructures(&read, 1,
                                                                          CaptureScope::Read);
  structures = ResolveOutput(resolver, someStructures, 2, MEMORY_PROPERTIES);
  Check("outputs: structures that keep what the command reads",
        structures != nullptr && structures[0].stype == read.stype &&
            structures[1].stype == MEMORY_PROPERTIES);
  const StructArrayArgument<ze_device_memory_properties_t> noArray;
  Check("outputs: no structures", ResolveOutput(resolver, noArray, 3) == nullptr);

  const uint64_t sizes[] = {16, 32};
  const ArrayArgument<uint64_t> sizeArg(sizes, 2);
  const size_t* sizePointer = AsParameter<const size_t*>(Resolve(resolver, sizeArg));
  Check("outputs: sizes as size_t", sizePointer != nullptr && sizePointer[1] == 32);
  const uint64_t* sizeOutput = ResolveOutput(resolver, sizeArg, 1);
  Check("outputs: keep inputs beyond the requested capacity",
        sizeOutput != nullptr && sizeOutput[1] == 32);

  const char text[] = "attr";
  ArrayArgument<char> buffer(text, 2);
  char** bufferPointer = ResolveIndirectOutput(resolver, buffer, 5);
  Check("outputs: a buffer passed by reference",
        bufferPointer != nullptr && *bufferPointer != nullptr &&
            *bufferPointer != buffer.Data.data() && buffer.Data.size() == 2 &&
            (*bufferPointer)[1] == 't' && (*bufferPointer)[4] == 0);
  ArrayArgument<char> noBuffer;
  Check("outputs: no buffer passed by reference",
        ResolveIndirectOutput(resolver, noBuffer, 5) == nullptr);
}

void TestNativeBinaryRecapture() {
  TestResolver resolver;
  const uint8_t recorded[] = {1, 2, 3};
  const size_t capacity = sizeof(recorded);
  ArrayArgument<uint64_t> size(&capacity, 1);
  ArrayArgument<uint8_t> binary(recorded, capacity);
  size_t* pSize = AsParameter<size_t*>(ResolveOutput(resolver, size, 1));
  uint8_t* pBinary = ResolveOutput(resolver, binary, Count(size));
  if (!pSize || !pBinary || pSize == size.Data.data() || pBinary == binary.Data.data()) {
    Check("native binary: independent output storage", false);
    return;
  }
  *pSize = 2;
  pBinary[1] = 42;
  Check("native binary: driver writes leave the command intact",
        Count(size) == capacity && binary.Data[1] == 2);

  // zeModuleGetNativeBinary recaptures the size before using it to recapture the binary.
  size = ArrayArgument<uint64_t>(pSize, 1);
  binary = ArrayArgument<uint8_t>(pBinary, *pSize);
  Check("native binary: recapture uses the returned size",
        Count(size) == 2 && binary.Data == std::vector<uint8_t>{1, 42});
  Check("native binary: outputs remain valid for post hooks", *pSize == 2 && pBinary[1] == 42);
}

void TestKernelTimestampsResults() {
  TestResolver resolver;
  const KernelTimestampsResultsArgument absent;
  Check("timestamps: null", Resolve(resolver, absent, 2) == nullptr);

  ze_kernel_timestamp_result_t recorded[2]{};
  ze_event_query_kernel_timestamps_results_ext_properties_t properties{};
  properties.stype = ZE_STRUCTURE_TYPE_EVENT_QUERY_KERNEL_TIMESTAMPS_RESULTS_EXT_PROPERTIES;
  properties.pKernelTimestampsBuffer = recorded;
  const uint32_t count = 2;
  const KernelTimestampsResultsArgument arg(&properties, &count, CaptureScope::All);
  auto* results = Resolve(resolver, arg, 5);
  Check("timestamps: the structure",
        results != nullptr && results->stype == properties.stype && results->pNext == nullptr);
  Check("timestamps: a buffer of its own", results != nullptr &&
                                               results->pKernelTimestampsBuffer != nullptr &&
                                               results->pKernelTimestampsBuffer != recorded);
  Check("timestamps: no buffer not passed",
        results != nullptr && results->pSynchronizedTimestampsBuffer == nullptr);
}

void TestRegisterHandles() {
  auto& handles = HandleMapService::Get();
  const auto first = reinterpret_cast<ze_device_handle_t>(uintptr_t{0x1000});
  HandleArrayArgument<ze_device_handle_t> devices(&first, 1);
  devices.Key = {21, 22};
  devices.Value.resize(2);
  RegisterHandles("zeDeviceGet", devices);
  Check("handles: by position", handles.GetHandle(21) == first);
  bool missing = false;
  try {
    handles.GetHandle(22);
  } catch (const std::runtime_error&) {
    missing = true;
  }
  Check("handles: one the replay did not find", missing);

  HandleArgument<ze_device_handle_t> released(first);
  released.Key = 21;
  ReleaseHandle(released);
  bool releasedMissing = false;
  try {
    handles.GetHandle(21);
  } catch (const std::runtime_error&) {
    releasedMissing = true;
  }
  Check("handles: released", releasedMissing);
  Check("handles: null for key 0", handles.GetHandle(0) == nullptr);
}

class TestRunner : public CommandRunnerBase {
public:
  TestRunner() : CommandRunnerBase("Test") {}
  void Run() override {
    CheckDecoded();
  }
  using CommandRunnerBase::WaitTimeout;

protected:
  void DecodeFrom(DecodeCursor& data) override {
    Decode(data, m_Command);
  }

private:
  UnsupportedCommand m_Command;
};

void TestCommandBounds() {
  const UnsupportedCommand command(7, "zeTest");
  std::vector<char> bytes(GetSize(command));
  Encode(command, bytes.data());
  TestRunner complete;
  complete.DecodeData(bytes.data(), bytes.size());
  Check("decode: a complete payload runs", !Throws([&] { complete.Run(); }));

  // The next byte is readable in the block, but does not belong to this command.
  TestRunner truncated;
  truncated.DecodeData(bytes.data(), bytes.size() - 1);
  Check("decode: a truncated payload is reported by Run", Throws([&] { truncated.Run(); }));
  TestRunner empty;
  empty.DecodeData(bytes.data(), 0);
  Check("decode: zero size does not permit unbounded reads", Throws([&] { empty.Run(); }));
}

void TestWaitTimeouts() {
  Check("waits: without a timeout after success",
        TestRunner::WaitTimeout(ZE_RESULT_SUCCESS, 5) == std::numeric_limits<uint64_t>::max());
  Check("waits: a query once after not ready",
        TestRunner::WaitTimeout(ZE_RESULT_NOT_READY, 5) == 0);
  Check("waits: as recorded after a failure",
        TestRunner::WaitTimeout(ZE_RESULT_ERROR_DEVICE_LOST, 5) == 5);
}

void TestAllocations() {
  auto& service = AllocationMapService::Get();
  uint8_t host[64]{};
  uint8_t device[32]{};
  constexpr uint64_t HOST = 0x100000;
  constexpr uint64_t DEVICE = 0x180000;
  service.Add(HOST, host, sizeof(host), AllocationKind::Host);
  service.Add(DEVICE, device, sizeof(device), AllocationKind::Device);
  Check("allocations: an address inside", service.Use(HOST + 16, 8) == host + 16);
  Check("allocations: the end stands for the allocation", service.Use(HOST + 64, 0) == host + 64);
  Check("allocations: of an unknown size", service.Use(HOST + 8, UNKNOWN_BYTES) == host + 8);
  Check("allocations: the last byte", service.Use(HOST + 63, 1) == host + 63);
  Check("allocations: no bytes beyond the end of host memory",
        Throws([&] { service.Use(HOST + 60, 32); }) && Throws([&] { service.Use(HOST, 65); }));
  Check("allocations: no bytes beyond the end of device memory",
        Throws([&] { service.Use(DEVICE + 24, 16); }));
  Check("allocations: null", service.Use(0, 0) == nullptr);
  Check("allocations: unknown memory of an unknown size",
        Throws([&] { service.Use(0x150000, UNKNOWN_BYTES); }));
  Check("allocations: updates of host memory", service.UpdateTarget(HOST + 8, 8) == host + 8);
  Check("allocations: no updates beyond the end",
        Throws([&] { service.UpdateTarget(HOST + 60, 8); }));
  Check("allocations: no updates of device memory",
        Throws([&] { service.UpdateTarget(DEVICE, 8); }));
  MemoryArgument hint;
  hint.Value = DEVICE + 32;
  Check("allocations: a place asked for at the end of memory", AddressHint(hint) == device + 32);
  hint.Value = 0x150000;
  Check("allocations: a place asked for in unknown memory is left to the driver",
        AddressHint(hint) == nullptr);

  service.Remove(DEVICE);
  Check("allocations: freed", Throws([&] { service.Use(DEVICE + 4, UNKNOWN_BYTES); }));
  service.Add(DEVICE, device, sizeof(device), AllocationKind::Device);
}

void TestMappedAllocationContents() {
  auto& service = AllocationMapService::Get();
  uint8_t fresh[16];
  uint8_t imported[16];
  std::memset(fresh, 0xAA, sizeof(fresh));
  std::memset(imported, 0xBB, sizeof(imported));
  MemoryArgument recorded;
  recorded.Value = 0xb00000;
  MapAllocation(recorded, fresh, sizeof(fresh), AllocationKind::Host);
  recorded.Value = 0xb10000;
  MapAllocation(recorded, imported, sizeof(imported), AllocationKind::Shared, true);
  Check("mapped: a new host allocation is cleared", fresh[0] == 0 && fresh[15] == 0);
  Check("mapped: an imported allocation keeps what the other API wrote",
        imported[0] == 0xBB && imported[15] == 0xBB);
  service.Remove(0xb00000);
  service.Remove(0xb10000);
}

void TestAdjacentPlainMemory() {
  auto& service = AllocationMapService::Get();
  uint8_t host[32]{};
  uint8_t device[32]{};
  constexpr uint64_t HOST = 0x900000;
  constexpr uint64_t DEVICE = 0xa00000;
  constexpr uint64_t AFTER_HOST = HOST + sizeof(host);
  constexpr uint64_t AFTER_DEVICE = DEVICE + sizeof(device);
  service.Add(HOST, host, sizeof(host), AllocationKind::Host);
  service.Add(DEVICE, device, sizeof(device), AllocationKind::Device);
  auto* plain = service.Use(AFTER_HOST, 16);
  Check("adjacent: a nonempty use places a separate buffer",
        plain != host + sizeof(host) && service.UpdateTarget(AFTER_HOST, 16) == plain);
  Check("adjacent: the end pointer still denotes the allocation for address lookups",
        service.Use(AFTER_HOST, 0) == host + sizeof(host) &&
            service.TranslateStoredAddress(AFTER_HOST) ==
                reinterpret_cast<uintptr_t>(host + sizeof(host)));
  Check("adjacent: a byte at the end pointer is of the buffer",
        service.Find(AFTER_HOST, false) == plain && service.Find(AFTER_DEVICE, false) == nullptr &&
            service.Find(AFTER_DEVICE) == device + sizeof(device));
  auto* updated = service.UpdateTarget(AFTER_DEVICE, 16);
  Check("adjacent: an update can place the buffer first, even after device memory",
        updated != device + sizeof(device) && service.Use(AFTER_DEVICE, 16) == updated);
  const auto ranges = service.PlainMemory();
  const std::tuple<uint64_t, const void*, size_t> range{AFTER_HOST, plain, 16};
  Check("adjacent: the plain range is where the player holds it",
        std::find(ranges.begin(), ranges.end(), range) != ranges.end());
  service.Remove(AFTER_HOST);
  service.Remove(AFTER_DEVICE);
  service.Remove(HOST);
  service.Remove(DEVICE);
}

void TestPlainMemoryPartlyAllocated() {
  auto& service = AllocationMapService::Get();
  uint8_t middle[32]{};
  uint8_t start[32]{};
  constexpr uint64_t PLAIN = 0xc00000;
  auto* plain = static_cast<uint8_t*>(service.Use(PLAIN, 96));
  service.Add(PLAIN + 32, middle, sizeof(middle), AllocationKind::Device);
  Check("partly allocated: the bytes before keep their place",
        service.Use(PLAIN, 32) == plain && service.UpdateTarget(PLAIN + 8, 8) == plain + 8);
  Check("partly allocated: the bytes after keep their place",
        service.Use(PLAIN + 64, 32) == plain + 64);
  Check("partly allocated: the allocation holds its bytes",
        service.Use(PLAIN + 40, 8) == middle + 8);
  service.Add(PLAIN - 16, start, sizeof(start), AllocationKind::Host);
  Check("partly allocated: the bytes after an allocation at the start keep their place",
        service.Use(PLAIN + 16, 16) == plain + 16);
  Check("partly allocated: the allocation at the start", service.Use(PLAIN - 8, 8) == start + 8);
  service.Remove(PLAIN - 16);
  Check("partly allocated: bytes of the removed allocation are unknown",
        Throws([&] { service.Use(PLAIN, UNKNOWN_BYTES); }));
  service.Add(PLAIN + 70, middle, 4, AllocationKind::Device);
  Check("partly allocated: bytes around one in the middle keep their place",
        service.Use(PLAIN + 64, 6) == plain + 64 && service.Use(PLAIN + 74, 22) == plain + 74);
  service.Remove(PLAIN + 70);
  service.Remove(PLAIN + 32);
  service.Remove(PLAIN + 16);
  service.Remove(PLAIN + 64);
  service.Remove(PLAIN + 74);
}

void TestPlainMemory() {
  auto& service = AllocationMapService::Get();
  constexpr uint64_t PLAIN = 0x200010;
  auto* first = static_cast<uint8_t*>(service.Use(PLAIN, 32));
  Check("plain: placed", first != nullptr);
  Check("plain: in the same place in its page",
        reinterpret_cast<uintptr_t>(first) % 4096 == PLAIN % 4096);
  first[31] = 7;
  Check("plain: inside", service.Use(PLAIN + 8, 8) == first + 8);
  Check("plain: the bytes after", service.Use(PLAIN + 32, 8) == first + 32);
  Check("plain: over bytes used apart", service.Use(PLAIN + 24, 16) == first + 24);
  Check("plain: in another page", service.Use(PLAIN + 8192, 8) == first + 8192);
  Check("plain: an update", service.UpdateTarget(PLAIN + 16, 8192) == first + 16);
  Check("plain: kept", first[31] == 7);
  Check("plain: the end of no size", service.Use(PLAIN + 40, 0) == first + 40);
  Check("plain: no placing into allocated memory", Throws([&] { service.Use(0x100000 - 8, 16); }));
  constexpr uint64_t WINDOW = AllocationMapService::PLAIN_WINDOW_SIZE;
  auto* across = static_cast<uint8_t*>(service.Use(5 * WINDOW - 8, 16));
  across[15] = 3;
  Check("plain: across windows, next to each other",
        service.Use(5 * WINDOW + 4, 4) == across + 12 &&
            service.Use(5 * WINDOW - 4, 8) == across + 4);
  auto* seventh = static_cast<uint8_t*>(service.Use(7 * WINDOW, 0));
  void* taken = VirtualAlloc(seventh + WINDOW, WINDOW, MEM_RESERVE, PAGE_NOACCESS);
  Check("plain: no placing across windows where the address space next to one is taken",
        Throws([&] { service.Use(8 * WINDOW - 8, 16); }));
  if (taken != nullptr) {
    VirtualFree(taken, 0, MEM_RELEASE);
  }

  auto* updated = service.UpdateTarget(0x300000, 16);
  Check("plain: placed by an update first", service.Use(0x300000, 16) == updated);

  constexpr uint64_t UNUSED = 0x400008;
  auto* none = static_cast<uint8_t*>(service.Use(UNUSED, 0));
  Check("plain: no bytes, in committed memory where they would be",
        none != nullptr && reinterpret_cast<uintptr_t>(none) % 4096 == UNUSED % 4096 && *none == 0);
  Check("plain: no bytes are not held", Throws([&] { service.Use(UNUSED, UNKNOWN_BYTES); }));
  Check("plain: bytes used later where no bytes were", service.Use(UNUSED, 8) == none);
  Check("plain: no bytes at the start of a window", service.Use(WINDOW, 0) != nullptr);

  // A size from a damaged stream must not wrap the end of the bytes around the address space,
  // where it would sort before their start.
  Check("plain: a size that wraps the end of a placed buffer",
        Throws([&] { service.Use(PLAIN, UINT64_MAX - PLAIN + 2); }));
  Check("plain: a size that wraps the end of unplaced bytes",
        Throws([&] { service.Use(0x500010, UINT64_MAX - 0x500010 + 2); }));
  Check("plain: bytes up to the end of the address space",
        Throws([&] { service.Use(UINT64_MAX - 3, 8); }));
  Check("plain: the last byte of the address space", Throws([&] { service.Use(UINT64_MAX, 1); }));
  Check("plain: a size that wraps in an update",
        Throws([&] { service.UpdateTarget(0x600000, UINT64_MAX - 0x600000 + 2); }));
  Check("plain: nothing was placed by the refused sizes",
        Throws([&] { service.Use(0x500010, UNKNOWN_BYTES); }));
  int allocation = 0;
  Check("allocations: a size that wraps the address space",
        Throws([&] { service.Add(UINT64_MAX - 7, &allocation, 16, AllocationKind::Device); }));
}

void TestStoredAddresses() {
  auto& service = AllocationMapService::Get();
  const uint64_t host = service.TranslateStoredAddress(0x100000);
  Check("stored: an allocation", host != 0x100000);
  Check("stored: the end of an allocation", service.TranslateStoredAddress(0x100040) == host + 64);
  Check("stored: device memory", service.TranslateStoredAddress(0x180008) != 0x180008);
  Check("stored: plain memory is not translated",
        service.TranslateStoredAddress(0x300000) == 0x300000);
  Check("stored: other numbers", service.TranslateStoredAddress(42) == 42);

  uint64_t words[3] = {0x100008, 0x300000, 42};
  service.TranslateStoredAddresses(0, reinterpret_cast<uint8_t*>(words), sizeof(words));
  Check("stored: words", words[0] == host + 8 && words[1] == 0x300000 && words[2] == 42);
  uint8_t unaligned[15]{};
  const uint64_t address = 0x100010;
  std::memcpy(unaligned + 7, &address, sizeof(address));
  service.TranslateStoredAddresses(0x200001, unaligned, sizeof(unaligned));
  uint64_t translated = 0;
  std::memcpy(&translated, unaligned + 7, sizeof(translated));
  Check("stored: words aligned in the address space", translated == host + 16);

  MemoryUpdateCommand update;
  update.m_Address = 0x500001;
  update.m_Regions = {{0, 15}};
  update.m_Data.assign(15, 0);
  std::memcpy(update.m_Data.data() + 7, &address, sizeof(address));
  UpdateMemory(update);
  std::memcpy(&translated, service.Use(0x500008, 8), sizeof(translated));
  Check("stored: words of an update aligned in the address space", translated == host + 16);
  update.m_Address = std::numeric_limits<uint64_t>::max() - 4;
  update.m_Regions = {{8, 1}};
  update.m_Data.assign(1, 0);
  Check("stored: no update past the end of the address space",
        Throws([&] { UpdateMemory(update); }));
  update.m_Address = 0x500001;
  update.m_Regions = {{1, std::numeric_limits<uint64_t>::max()}};
  Check("stored: no update of more bytes than the address space holds",
        Throws([&] { UpdateMemory(update); }));

  uint8_t function[2]{};
  constexpr uint64_t FUNCTION = 0x600000;
  const auto module = reinterpret_cast<ze_module_handle_t>(uintptr_t{0x7100});
  MapFunctionPointer(FUNCTION, function, module);
  const auto functionReplay = reinterpret_cast<uintptr_t>(function);
  Check("stored: a function", service.TranslateStoredAddress(FUNCTION) == functionReplay);
  Check("stored: only the address of a function",
        service.TranslateStoredAddress(FUNCTION + 8) == FUNCTION + 8);
  Check("stored: no updates of a function", Throws([&] { service.UpdateTarget(FUNCTION, 8); }));

  ReplayArgumentResolver resolver;
  const uint64_t argument = 0x100008;
  const KernelArgumentValue arg(&argument, sizeof(argument), CaptureScope::Read);
  const auto* value = static_cast<const uint64_t*>(Resolve(resolver, arg));
  Check("stored: kernel arguments", value != nullptr && *value == host + 8);
  const KernelArgumentValue functionArg(&FUNCTION, sizeof(FUNCTION), CaptureScope::Read);
  const auto* functionValue = static_cast<const uint64_t*>(Resolve(resolver, functionArg));
  Check("stored: kernel arguments of functions",
        functionValue != nullptr && *functionValue == functionReplay);
  const KernelArgumentValue plain(&words[1], sizeof(words[1]), CaptureScope::Read);
  Check("stored: kernel arguments of plain memory",
        Resolve(resolver, plain) == plain.Bytes.Data.data());

  uint64_t replayed[5] = {host + 8, host + 64, functionReplay, 0x300000, 42};
  size_t ambiguous = 0;
  const size_t changed = service.RecordedAddresses(reinterpret_cast<uint8_t*>(replayed),
                                                   sizeof(replayed), 0, &ambiguous);
  Check("recorded: the addresses of the stream",
        changed == 3 && replayed[0] == 0x100008 && replayed[1] == 0x100040 &&
            replayed[2] == FUNCTION && replayed[3] == 0x300000 && replayed[4] == 42 &&
            ambiguous == 0);
  uint8_t adjacent[16]{};
  service.Add(0x900000, adjacent, 8, AllocationKind::Host);
  service.Add(0x910000, adjacent + 8, 8, AllocationKind::Host);
  uint64_t boundary = reinterpret_cast<uintptr_t>(adjacent + 8);
  service.RecordedAddresses(reinterpret_cast<uint8_t*>(&boundary), sizeof(boundary), 0, &ambiguous);
  Check("recorded: the start of one allocation and the end of another",
        boundary == 0x910000 && ambiguous == 1);
  service.Remove(0x900000);
  service.Remove(0x910000);
  uint64_t gone = reinterpret_cast<uintptr_t>(adjacent);
  Check("recorded: not the address of a removed allocation",
        service.RecordedAddresses(reinterpret_cast<uint8_t*>(&gone), sizeof(gone), 0, &ambiguous) ==
                0 &&
            gone == reinterpret_cast<uintptr_t>(adjacent));

  service.SetTranslateStoredAddresses(false);
  Check("stored: not translated when turned off", Resolve(resolver, arg) == arg.Bytes.Data.data());
  uint64_t untouched = host + 8;
  Check("recorded: not translated when turned off",
        service.RecordedAddresses(reinterpret_cast<uint8_t*>(&untouched), sizeof(untouched), 0,
                                  nullptr) == 0 &&
            untouched == host + 8);
  service.SetTranslateStoredAddresses(true);

  constexpr uint64_t OTHER_FUNCTION = 0x610000;
  MapFunctionPointer(OTHER_FUNCTION, function + 1,
                     reinterpret_cast<ze_module_handle_t>(uintptr_t{0x7200}));
  UnmapModule(module);
  Check("stored: no function of a destroyed module",
        service.TranslateStoredAddress(FUNCTION) == FUNCTION);
  Check("stored: functions of other modules and memory kept",
        service.TranslateStoredAddress(OTHER_FUNCTION) ==
                reinterpret_cast<uintptr_t>(function + 1) &&
            *static_cast<const uint64_t*>(Resolve(resolver, arg)) == host + 8);
}

void TestFillPatterns() {
  auto& service = AllocationMapService::Get();
  constexpr uint64_t DEVICE = 0x800000;
  uint8_t device[64]{};
  service.Add(DEVICE, device, sizeof(device), AllocationKind::Device);
  const auto replay = reinterpret_cast<uintptr_t>(device);
  ReplayArgumentResolver resolver;
  MemoryArgument destination;
  destination.Value = DEVICE;
  const uint64_t words[] = {DEVICE + 8, 42, 0, DEVICE + 32};
  const ArrayArgument<uint8_t> pattern(reinterpret_cast<const uint8_t*>(words), sizeof(words));
  const uint64_t expected[] = {replay + 8, 42, 0, replay + 32};
  const void* resolved = ResolveFillPattern(resolver, destination, pattern);
  Check("fill: addresses among other words",
        resolved != nullptr && std::memcmp(resolved, expected, sizeof(expected)) == 0);
  Check("fill: the recorded pattern is unchanged",
        std::memcmp(pattern.Data.data(), words, sizeof(words)) == 0);

  service.SetTranslateStoredAddresses(false);
  Check("fill: disabled",
        ResolveFillPattern(resolver, destination, pattern) == pattern.Data.data());
  service.SetTranslateStoredAddresses(true);
  Check("fill: null", ResolveFillPattern(resolver, destination, {}) == nullptr);
  Check("fill: null destination", ResolveFillPattern(resolver, {}, pattern) == pattern.Data.data());
  const ArrayArgument<uint8_t> empty(PresenceTag{}, words);
  Check("fill: present but empty", ResolveFillPattern(resolver, destination, empty) != nullptr);
  const ArrayArgument<uint8_t> small(pattern.Data.data(), 4);
  Check("fill: short pattern",
        ResolveFillPattern(resolver, destination, small) == small.Data.data());

  const ArrayArgument<uint8_t> word(pattern.Data.data(), sizeof(uint64_t));
  const void* single = ResolveFillPattern(resolver, destination, word);
  Check("fill: a single address",
        single != nullptr && std::memcmp(single, expected, sizeof(uint64_t)) == 0);
  destination.Value = DEVICE + 1;
  const void* partial = ResolveFillPattern(resolver, destination, word);
  Check("fill: no complete aligned word",
        partial != nullptr && std::memcmp(partial, words, sizeof(uint64_t)) == 0);
  uint8_t bytes[16]{};
  std::memcpy(bytes + 7, words, sizeof(uint64_t));
  const ArrayArgument<uint8_t> unaligned(bytes, sizeof(bytes));
  const void* aligned = ResolveFillPattern(resolver, destination, unaligned);
  std::memcpy(bytes + 7, expected, sizeof(uint64_t));
  Check("fill: words aligned at the recorded destination",
        aligned != nullptr && std::memcmp(aligned, bytes, sizeof(bytes)) == 0);
  service.Remove(DEVICE);
  Check("fill: earlier arguments live with the resolver",
        resolved != nullptr && std::memcmp(resolved, expected, sizeof(expected)) == 0);
}

void TestKernelArgumentObjects() {
  TestResolver resolver;
  const uint32_t number = 7;
  const KernelArgumentValue value(&number, sizeof(number), CaptureScope::Read);
  Check("kernel arguments: matching byte count",
        !Throws([&] { CheckInputRange("pArgValue", value, sizeof(number)); }));
  Check("kernel arguments: reject a mismatched byte count in either direction",
        Throws([&] { CheckInputRange("pArgValue", value, 64); }) &&
            Throws([&] { CheckInputRange("pArgValue", value, 1); }));
  KernelArgumentValue local(nullptr, 64, CaptureScope::Read);
  Check("kernel arguments: local memory needs no payload",
        !Throws([&] { CheckInputRange("pArgValue", local, 64); }) && !Resolve(resolver, local));
  for (auto object : {KernelArgumentObject::Image, KernelArgumentObject::Sampler}) {
    local.Object = object;
    KernelArgumentValue shortHandle(&number, 1, CaptureScope::Read);
    shortHandle.Object = object;
    Check("kernel arguments: an object needs a present handle of the right size",
          Throws([&] { CheckInputRange("pArgValue", local, sizeof(void*)); }) &&
              Throws([&] { CheckInputRange("pArgValue", shortHandle, 1); }) &&
              Throws([&] { CheckInputRange("pArgValue", shortHandle, sizeof(void*)); }));
  }
  const auto* bytes = static_cast<const uint32_t*>(Resolve(resolver, value));
  Check("kernel arguments: the bytes of a value", bytes != nullptr && *bytes == 7);
  const uint64_t address = MAPPED_BASE + 8;
  const KernelArgumentValue small(&address, 4, CaptureScope::Read);
  Check("kernel arguments: no address in other sizes",
        Resolve(resolver, small) == small.Bytes.Data.data());

  const auto recorded = reinterpret_cast<ze_sampler_handle_t>(uintptr_t{0x9000});
  KernelArgumentValue sampler(&recorded, sizeof(recorded), CaptureScope::Read);
  sampler.Object = KernelArgumentObject::Sampler;
  sampler.Key = 12;
  const auto* handle = static_cast<void* const*>(Resolve(resolver, sampler));
  Check("kernel arguments: the handle of the key",
        handle != nullptr && *handle == reinterpret_cast<void*>(HANDLE_BASE + 12));
  Check("kernel arguments: of the type of the object",
        resolver.Types.size() == 1 && resolver.Types[0] == typeid(ze_sampler_handle_t));

  ze_mutable_kernel_argument_exp_desc_t desc{ZE_STRUCTURE_TYPE_MUTABLE_KERNEL_ARGUMENT_EXP_DESC};
  desc.argSize = sizeof(recorded);
  desc.pArgValue = &recorded;
  Structure<ze_mutable_kernel_argument_exp_desc_t> descArg(desc, CaptureScope::All);
  descArg.m_pArgValue.Object = KernelArgumentObject::Image;
  descArg.m_pArgValue.Key = 13;
  ze_mutable_kernel_argument_exp_desc_t filled{};
  ResolveStructure(resolver, descArg, filled);
  Check("kernel arguments: in a structure", filled.pArgValue != nullptr &&
                                                filled.pArgValue != &recorded &&
                                                *static_cast<void* const*>(filled.pArgValue) ==
                                                    reinterpret_cast<void*>(HANDLE_BASE + 13));
  descArg.m_argSize.Value = 64;
  Check("kernel arguments: reject an oversized mutable image before resolving its handle",
        Throws([&] { ResolveStructure(resolver, descArg, filled); }) && resolver.Types.size() == 2);

  KernelArgumentValue image(&address, sizeof(address), CaptureScope::Read);
  image.Object = KernelArgumentObject::Image;
  image.Key = 14;
  Check("kernel arguments: no address in objects",
        *static_cast<void* const*>(Resolve(resolver, image)) ==
            reinterpret_cast<void*>(HANDLE_BASE + 14));

  ze_mutable_kernel_argument_ext_desc_t extDesc{ZE_STRUCTURE_TYPE_MUTABLE_KERNEL_ARGUMENT_EXT_DESC};
  extDesc.argSize = sizeof(address);
  extDesc.pArgValue = &address;
  Structure<ze_mutable_kernel_argument_ext_desc_t> extArg(extDesc, CaptureScope::All);
  ze_mutable_kernel_argument_ext_desc_t extFilled{};
  ResolveStructure(resolver, extArg, extFilled);
  Check("kernel arguments: an address in a structure",
        extFilled.pArgValue != nullptr &&
            *static_cast<const uint64_t*>(extFilled.pArgValue) == address + ADDRESS_OFFSET);
  extArg.m_argSize.Value = 64;
  Check("kernel arguments: reject a mutable value shorter than argSize",
        Throws([&] { ResolveStructure(resolver, extArg, extFilled); }));
}

void TestCommandIds() {
  auto& service = CommandIdMapService::Get();
  service.Add(5, 1, 11);
  service.Add(6, 1, 21);
  Check("command ids: by command list",
        service.Translate(5, 1) == 11 && service.Translate(6, 1) == 21);
  Check("command ids: unknown", Throws([&] { service.Translate(5, 2); }));
  HandleArgument<ze_command_list_handle_t> list;
  list.Key = 5;
  service.Add(5, 2, 12);
  const auto handle = reinterpret_cast<ze_command_list_handle_t>(HANDLE_BASE + 8);
  HandleArrayArgument<ze_command_list_handle_t> clone(&handle, 1);
  clone.Key[0] = 8;
  CloneCommandIds(list, clone);
  Check("command ids: cloned", service.Translate(8, 1) == 11 && service.Translate(8, 2) == 12);
  service.Add(8, 1, 81);
  Check("command ids: changes to the clone are independent", service.Translate(5, 1) == 11);
  UnmapCommandIds(list);
  Check("command ids: gone with the command list", Throws([&] { service.Translate(5, 1); }));
  Check("command ids: the clone survives the original",
        service.Translate(8, 1) == 81 && service.Translate(8, 2) == 12);
  service.Remove(8);
  Check("command ids: gone with the clone", Throws([&] { service.Translate(8, 2); }));
  Check("command ids: of other command lists kept", service.Translate(6, 1) == 21);

  list.Key = 7;
  const uint64_t recordedId = 3;
  const uint64_t replayId = 33;
  MapCommandId(list, ArrayArgument<uint64_t>(&recordedId, 1), &replayId);
  ReplayArgumentResolver replayResolver;
  replayResolver.SetCommandList(7);
  Check("command ids: written by a command", replayResolver.ResolveCommandId(3) == 33);

  TestResolver resolver;
  resolver.SetCommandList(2);
  ze_mutable_group_size_exp_desc_t desc{ZE_STRUCTURE_TYPE_MUTABLE_GROUP_SIZE_EXP_DESC};
  desc.commandId = 4;
  desc.groupSizeX = 8;
  const Structure<ze_mutable_group_size_exp_desc_t> arg(desc, CaptureScope::All);
  ze_mutable_group_size_exp_desc_t filled{};
  ResolveStructure(resolver, arg, filled);
  Check("command ids: in a structure",
        filled.commandId == 2 * COMMAND_LIST_FACTOR + 4 && filled.groupSizeX == 8);
  const uint64_t ids[] = {1, 2};
  const uint64_t* resolved = ResolveCommandIds(resolver, ArrayArgument<uint64_t>(ids, 2));
  Check("command ids: arrays", resolved != nullptr && resolved[0] == 2 * COMMAND_LIST_FACTOR + 1 &&
                                   resolved[1] == 2 * COMMAND_LIST_FACTOR + 2);
}

void TestIpcHandles() {
  ze_ipc_mem_handle_t recorded{};
  recorded.data[0] = 1;
  ze_ipc_mem_handle_t replay{};
  replay.data[0] = 2;
  MapIpcHandle(StructArrayArgument<ze_ipc_mem_handle_t>(&recorded, 1, CaptureScope::All), &replay);
  ze_ipc_mem_handle_t handle = recorded;
  Check("ipc: a handle the stream got",
        ReplaysIpcHandle(ZE_RESULT_SUCCESS, handle) && handle.data[0] == 2);

  ze_ipc_mem_handle_t shared{};
  shared.data[0] = 3;
  MapIpcHandle(StructArrayArgument<ze_ipc_mem_handle_t>(Presence, &shared), &replay);
  Check("ipc: a handle of another process keeps a failure",
        !ReplaysIpcHandle(ZE_RESULT_ERROR_INVALID_ARGUMENT, shared) && shared.data[0] == 3);
  Check("ipc: a handle of another process that worked",
        Throws([&] { ReplaysIpcHandle(ZE_RESULT_SUCCESS, shared); }));

  ze_ipc_event_pool_handle_t recordedPool{};
  recordedPool.data[0] = 1;
  ze_ipc_event_pool_handle_t replayPool{};
  replayPool.data[0] = 4;
  ze_ipc_event_pool_handle_t pool = recordedPool;
  Check("ipc: no handle of memory for an event pool of the same bytes",
        Throws([&] { ReplaysIpcHandle(ZE_RESULT_SUCCESS, pool); }));
  MapIpcHandle(StructArrayArgument<ze_ipc_event_pool_handle_t>(&recordedPool, 1, CaptureScope::All),
               &replayPool);
  Check("ipc: a handle of an event pool the stream got",
        ReplaysIpcHandle(ZE_RESULT_SUCCESS, pool) && pool.data[0] == 4);
  UnmapIpcHandle(Structure<ze_ipc_event_pool_handle_t>(recordedPool, CaptureScope::All));
  pool = recordedPool;
  Check("ipc: a handle of an event pool put",
        !ReplaysIpcHandle(ZE_RESULT_ERROR_INVALID_ARGUMENT, pool));

  handle = recorded;
  Check("ipc: handles of memory kept", ReplaysIpcHandle(ZE_RESULT_SUCCESS, handle));
  UnmapIpcHandle(Structure<ze_ipc_mem_handle_t>(recorded, CaptureScope::All));
  handle = recorded;
  Check("ipc: a handle put", !ReplaysIpcHandle(ZE_RESULT_ERROR_INVALID_ARGUMENT, handle));
}

void TestImportedWindowsHandles() {
  auto& exports = stream::ExternalHandleService::Get();
  void* const replayed = reinterpret_cast<void*>(uintptr_t{0x7600});
  const stream::ObjectId owner = stream::MakeObjectId(stream::VulkanObjectKind::Semaphore, 6);
  exports.AddReplayedExport(owner, 200, replayed, false);

  ze_external_semaphore_win32_ext_desc_t win32{ZE_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_WIN32_EXT_DESC};
  ze_external_semaphore_ext_desc_t desc{ZE_STRUCTURE_TYPE_EXTERNAL_SEMAPHORE_EXT_DESC, &win32,
                                        ZE_EXTERNAL_SEMAPHORE_EXT_FLAG_OPAQUE_WIN32};
  StructArrayArgument<ze_external_semaphore_ext_desc_t> arg(&desc, 1, CaptureScope::All);
  auto* node = dynamic_cast<ChainNodeOf<ze_external_semaphore_win32_ext_desc_t>*>(
      arg.Value[0].m_pNext.Next.get());
  Check("imported handles: in the chain", node != nullptr && !node->Value.m_handle.HasValue);
  if (node == nullptr) {
    return;
  }
  TestResolver resolver;
  const auto handleOf = [&] {
    const auto* filled =
        static_cast<const ze_external_semaphore_win32_ext_desc_t*>(Resolve(resolver, arg)->pNext);
    return filled->handle;
  };
  Check("imported handles: none", handleOf() == nullptr);
  node->Value.m_handle.HasValue = true;
  node->Value.m_handle.ExportKey = 200;
  Check("imported handles: the handle the replayed export returned", handleOf() == replayed);
  node->Value.m_handle.ExportKey = 201;
  Check("imported handles: an export that was not replayed", Throws([&] { handleOf(); }));
  node->Value.m_handle.ExportKey = ExternalHandleArgument::NO_EXPORT;
  Check("imported handles: an import that failed in the recording", handleOf() == nullptr);

  ze_external_memory_import_win32_handle_t memory{ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMPORT_WIN32};
  memory.flags = ZE_EXTERNAL_MEMORY_TYPE_FLAG_OPAQUE_WIN32;
  memory.name = L"memory";
  Structure<ze_external_memory_import_win32_handle_t> memoryArg(memory, CaptureScope::All);
  memoryArg.m_handle.HasValue = true;
  memoryArg.m_handle.ExportKey = 200;
  ze_external_memory_import_win32_handle_t filled{};
  ResolveStructure(resolver, memoryArg, filled);
  Check("imported handles: memory gets the handle, and no name",
        memoryArg.m_name.HasValue && filled.handle == replayed && filled.name == nullptr);
  exports.RemoveReplayedExports(owner);
}

void TestExportedWindowsHandles() {
  auto& exports = stream::ExternalHandleService::Get();
  void* const exported = reinterpret_cast<void*>(uintptr_t{0x7700});
  ze_external_memory_export_win32_handle_t win32{ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_EXPORT_WIN32};
  win32.flags = ZE_EXTERNAL_MEMORY_TYPE_FLAG_OPAQUE_WIN32_KMT;
  win32.handle = exported;
  ze_image_allocation_ext_properties_t properties{ZE_STRUCTURE_TYPE_IMAGE_ALLOCATION_EXT_PROPERTIES,
                                                  &win32};

  StructArrayArgument<ze_image_allocation_ext_properties_t> arg(&properties, 1, CaptureScope::All);
  auto* node = dynamic_cast<ChainNodeOf<ze_external_memory_export_win32_handle_t>*>(
      arg.Value[0].m_pNext.Next.get());
  Check("exported handles: in the chain", node != nullptr && node->Value.m_handle.HasValue);
  ze_external_memory_export_win32_handle_t filled{};
  if (node != nullptr) {
    TestResolver resolver;
    filled.handle = exported;
    ResolveStructure(resolver, node->Value, filled);
  }
  Check("exported handles: the driver writes the handle", filled.handle == nullptr);

  KeepImageExports(&properties, 7, 300);
  Check("exported handles: kept for the image", exports.GetReplayedExport(300) == exported);
  ImageExportsReleased(7);
  Check("exported handles: released with the image", exports.GetReplayedExport(300) == nullptr);
  properties.pNext = nullptr;
  KeepImageExports(&properties, 7, 301);
  Check("exported handles: none", exports.GetReplayedExport(301) == nullptr);
}

void TestCopyRegions() {
  TestResolver resolver;
  MemoryArgument memory;
  memory.Value = 0x4000;
  ze_copy_region_t region{4, 1, 0, 8, 2, 1};
  void* pointer = ResolveRegion(resolver, memory, &region, 16, 0);
  Check("regions: the bytes the region uses", resolver.Addresses.size() == 1 &&
                                                  resolver.Addresses[0].first == 0x4000 + 20 &&
                                                  resolver.Addresses[0].second == 24);
  Check("regions: the memory of the argument",
        pointer == reinterpret_cast<void*>(uintptr_t{0x4000 + ADDRESS_OFFSET}));
}

ze_image_desc_t ImageDesc(ze_image_type_t type,
                          ze_image_format_layout_t layout,
                          uint32_t width,
                          uint32_t height,
                          uint32_t depth,
                          uint32_t arraylevels) {
  ze_image_desc_t desc{ZE_STRUCTURE_TYPE_IMAGE_DESC};
  desc.type = type;
  desc.format.layout = layout;
  desc.width = width;
  desc.height = height;
  desc.depth = depth;
  desc.arraylevels = arraylevels;
  return desc;
}

void TestImageHostBytes() {
  const auto rgba = ImageDesc(ZE_IMAGE_TYPE_2D, ZE_IMAGE_FORMAT_LAYOUT_8_8_8_8, 640, 480, 1, 0);
  Check("image bytes: a whole 2D image", ImageHostBytes(rgba, nullptr, 0, 0) == 640 * 480 * 4);
  const ze_image_region_t region{4, 1, 0, 8, 2, 1};
  Check("image bytes: a region, packed", ImageHostBytes(rgba, &region, 0, 0) == 8 * 4 * 2);
  Check("image bytes: a region, rows apart", ImageHostBytes(rgba, &region, 64, 0) == 64 + 32);

  const auto volume = ImageDesc(ZE_IMAGE_TYPE_3D, ZE_IMAGE_FORMAT_LAYOUT_32, 4, 4, 3, 0);
  Check("image bytes: a whole 3D image", ImageHostBytes(volume, nullptr, 0, 0) == 4 * 4 * 3 * 4);
  Check("image bytes: slices apart",
        ImageHostBytes(volume, nullptr, 0, 100) == 2 * 100 + 3 * 16 + 16);

  const auto layers1D = ImageDesc(ZE_IMAGE_TYPE_1DARRAY, ZE_IMAGE_FORMAT_LAYOUT_16, 10, 3, 1, 3);
  Check("image bytes: a whole 1D array", ImageHostBytes(layers1D, nullptr, 0, 0) == 10 * 2 * 3);
  Check("image bytes: layers of a 1D array apart",
        ImageHostBytes(layers1D, nullptr, 0, 32) == 2 * 32 + 10 * 2);
  const ze_image_region_t twoLayers{0, 1, 0, 10, 2, 1};
  Check("image bytes: layers of a 1D array in a region",
        ImageHostBytes(layers1D, &twoLayers, 0, 32) == 32 + 10 * 2);

  const auto layers2D = ImageDesc(ZE_IMAGE_TYPE_2DARRAY, ZE_IMAGE_FORMAT_LAYOUT_8, 4, 2, 3, 3);
  Check("image bytes: a whole 2D array", ImageHostBytes(layers2D, nullptr, 0, 0) == 4 * 2 * 3);

  const auto line = ImageDesc(ZE_IMAGE_TYPE_1D, ZE_IMAGE_FORMAT_LAYOUT_32_32_32_32, 5, 0, 0, 0);
  Check("image bytes: a whole 1D image", ImageHostBytes(line, nullptr, 0, 0) == 5 * 16);

  const auto media = ImageDesc(ZE_IMAGE_TYPE_2D, ZE_IMAGE_FORMAT_LAYOUT_NV12, 64, 64, 1, 0);
  Check("image bytes: a media format", ImageHostBytes(media, nullptr, 0, 0) == UNKNOWN_IMAGE_BYTES);
}

void TestImageCopies() {
  auto* image = reinterpret_cast<ze_image_handle_t>(uintptr_t{0x9000});
  auto& images = ImageService::Get();
  images.Created(image, ImageDesc(ZE_IMAGE_TYPE_2D, ZE_IMAGE_FORMAT_LAYOUT_8_8, 16, 8, 1, 0));
  TestResolver resolver;
  MemoryArgument memory;
  memory.Value = 0x4000;
  void* pointer = ResolveImageCopy(resolver, memory, image, nullptr, 0, 0);
  Check("image copies: the bytes of the image", resolver.Addresses.size() == 1 &&
                                                    resolver.Addresses[0].first == 0x4000 &&
                                                    resolver.Addresses[0].second == 16 * 8 * 2);
  Check("image copies: the memory of the argument",
        pointer == reinterpret_cast<void*>(uintptr_t{0x4000 + ADDRESS_OFFSET}));
  images.Destroyed(image);
  ResolveImageCopy(resolver, memory, image, nullptr, 0, 0);
  Check("image copies: an unknown image",
        resolver.Addresses.size() == 2 && resolver.Addresses[1].second == UNKNOWN_BYTES);

  images.Created(image, ImageDesc(ZE_IMAGE_TYPE_2D, ZE_IMAGE_FORMAT_LAYOUT_8_8, 16, 8, 1, 0), 1);
  images.Created(image, ImageDesc(ZE_IMAGE_TYPE_2D, ZE_IMAGE_FORMAT_LAYOUT_8_8, 32, 8, 1, 0), 2);
  images.Destroyed(image, 1);
  Check("image copies: a late destroy preserves the reused handle",
        images.HostBytes(image, nullptr, 0, 0) == 32 * 8 * 2);
  images.Destroyed(image, 2);
  Check("image copies: the matching destroy removes the image",
        images.HostBytes(image, nullptr, 0, 0) == UNKNOWN_IMAGE_BYTES);
}

void TestBlockingCalls() {
  int queue = 0;
  int list = 0;
  BlockingCallService service;
  service.QueueCreated(&queue, ZE_COMMAND_QUEUE_MODE_SYNCHRONOUS);
  service.CommandListCreated(&list, ZE_COMMAND_QUEUE_MODE_DEFAULT);
  Check("blocking: a synchronous queue blocks", service.Blocks(&queue));
  Check("blocking: a default immediate list may block", service.Blocks(&list));
  // A list that joined a capture, or left it by a pause, without a command that names it.
  int fork = 0;
  service.CommandListCreated(&fork, ZE_COMMAND_QUEUE_MODE_DEFAULT);
  std::vector<const void*> capturing;
  unsigned queries = 0;
  bool askedAboutQueue = false;
  service.SetCaptureQuery([&](const void* commandList) {
    ++queries;
    askedAboutQueue = askedAboutQueue || commandList == &queue;
    return std::find(capturing.begin(), capturing.end(), commandList) != capturing.end();
  });
  Check("blocking: no question to the driver without a capture",
        service.Blocks(&list) && queries == 0);
  service.GraphCaptureStarted();
  capturing = {&list};
  Check("blocking: not a list that captures into a graph",
        !service.Blocks(&list) && service.Blocks(&fork));
  Check("blocking: a queue keeps blocking while a graph is captured, and is not asked about",
        service.Blocks(&queue) && !askedAboutQueue);
  capturing = {&list, &fork};
  Check("blocking: not a list that joined the capture", !service.Blocks(&fork));
  capturing = {&list};
  Check("blocking: a list whose capture was paused", service.Blocks(&fork));
  capturing = {};
  Check("blocking: a list that stopped capturing", service.Blocks(&list));
  service.GraphCaptureEnded();
  service.GraphCaptureEnded();
  queries = 0;
  Check("blocking: no question after the capture ended", service.Blocks(&list) && queries == 0);
  service.Destroyed(&fork);
  service.Destroyed(&queue);
  Check("blocking: not a destroyed queue", !service.Blocks(&queue));
  service.QueueCreated(&queue, ZE_COMMAND_QUEUE_MODE_DEFAULT);
  Check("blocking: a default queue may block", service.Blocks(&queue));
  service.QueueCreated(&queue, ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS);
  Check("blocking: not an asynchronous queue", !service.Blocks(&queue));

  using Calls = std::vector<std::pair<uint32_t, uint64_t>>;
  std::vector<uint64_t> finished;
  std::promise<void> signal;
  std::atomic<bool> returned{false};
  service.Called(
      "call", 1, 10,
      [signaled = signal.get_future().share(), &returned] {
        signaled.wait();
        returned = true;
      },
      [&] { finished.push_back(10); });
  Check("blocking: started", service.PendingCalls() == Calls{{1, 10}});
  Check("blocking: a call that waits has not returned",
        !service.Wait(std::chrono::milliseconds(10)));
  // What the stream has before the return, which the call waits for.
  signal.set_value();
  Check("blocking: waiting for a call does not finish it",
        service.Wait(std::chrono::seconds(10)) && finished.empty() &&
            service.PendingCalls() == Calls{{1, 10}});
  service.Returned(2, 10);
  Check("blocking: not finished at a return of another thread", finished.empty());
  service.Returned(1, 10);
  Check("blocking: finished at its return",
        returned && finished == std::vector<uint64_t>{10} && service.PendingCalls().empty());
  service.Returned(1, 11);
  Check("blocking: nothing at the return of a call that was not started", finished.size() == 1);

  std::thread::id first;
  std::thread::id second;
  std::thread::id concurrent;
  std::promise<void> hold;
  service.Called(
      "first", 1, 12, [&] { first = std::this_thread::get_id(); }, [] {});
  service.Returned(1, 12);
  service.Called(
      "second", 1, 13,
      [&, held = hold.get_future().share()] {
        second = std::this_thread::get_id();
        held.wait();
      },
      [] {});
  service.Called(
      "concurrent", 2, 14, [&] { concurrent = std::this_thread::get_id(); }, [] {});
  service.Returned(2, 14);
  hold.set_value();
  service.Returned(1, 13);
  Check("blocking: a thread is reused after its call returned", first == second);
  Check("blocking: a call started while another runs has a thread of its own",
        concurrent != second && concurrent != std::this_thread::get_id());

  service.Called(
      "throws", 3, 30, [] { throw std::runtime_error("call"); }, [&] { finished.push_back(30); });
  Check("blocking: what the call threw, at its return", Throws([&] { service.Returned(3, 30); }));
  Check("blocking: a call that threw is not finished", finished.size() == 1);

  std::promise<void> release;
  service.Called(
      "stuck", 2, 21, [released = release.get_future().share()] { released.wait(); },
      [&] { finished.push_back(21); });
  std::promise<void> ready;
  service.Called(
      "ended", 1, 22, [&] { ready.set_value(); }, [&] { finished.push_back(22); });
  ready.get_future().wait();
  const uint64_t timedOut = service.FinishAll(std::chrono::milliseconds(100));
  release.set_value();
  Check("blocking: the timeout counts as a replay failure", timedOut == 1);
  Check("blocking: the end finishes later calls but skips the timed-out call",
        finished == std::vector<uint64_t>{10, 22} && service.PendingCalls().empty());
  Check("blocking: the timeout is reported only once", service.FinishAll() == 0);

  service.Called(
      "throws at the end", 3, 40, [] { throw std::runtime_error("call"); },
      [&] { finished.push_back(40); });
  service.Called(
      "after the throw", 3, 41, [] {}, [&] { finished.push_back(41); });
  Check("blocking: a call that threw at the end is a replay failure", service.FinishAll() == 1);
  Check("blocking: the end finishes the calls after one that threw",
        finished == std::vector<uint64_t>{10, 22, 41} && service.PendingCalls().empty());
}

ze_result_t ZE_APICALL FirstQueryStatus(ze_event_handle_t) {
  return ZE_RESULT_NOT_READY;
}

ze_result_t ZE_APICALL ResolvedQueryStatus(ze_event_handle_t) {
  return ZE_RESULT_SUCCESS;
}

// The table gets the real function at the first call, after the plugins got theirs.
void TestPluginDriverFunctions() {
  auto& entry = g_DispatchTable.zeEventQueryStatus;
  const auto original = entry.load();
  entry.store(&FirstQueryStatus);
  const auto functions = MakePluginDriverFunctions();
  entry.store(&ResolvedQueryStatus);
  Check("the functions of plugins call what the dispatch table holds now",
        functions.zeEventQueryStatus(nullptr) == ZE_RESULT_SUCCESS);
  entry.store(original);
}

} // namespace

} // namespace gits::levelzero

int main() {
  using namespace gits::levelzero;
  TestModuleDescriptor();
  TestModuleProgram();
  TestModuleConstantChecks();
  TestChain();
  TestHandlesAndAddresses();
  TestWrittenStructure();
  TestArraysWithoutElements();
  TestInputRanges();
  TestOutputs();
  TestNativeBinaryRecapture();
  TestKernelTimestampsResults();
  TestRegisterHandles();
  TestCommandBounds();
  TestWaitTimeouts();
  TestAllocations();
  TestAdjacentPlainMemory();
  TestMappedAllocationContents();
  TestPlainMemoryPartlyAllocated();
  TestPlainMemory();
  TestStoredAddresses();
  TestFillPatterns();
  TestIpcHandles();
  TestImportedWindowsHandles();
  TestExportedWindowsHandles();
  TestCopyRegions();
  TestImageHostBytes();
  TestImageCopies();
  TestKernelArgumentObjects();
  TestCommandIds();
  TestBlockingCalls();
  TestPluginDriverFunctions();
  if (g_Failures != 0) {
    std::cout << g_Failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "All checks passed" << std::endl;
  return 0;
}
