// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "replayArguments.h"

#include <cstdint>
#include <cstring>
#include <iostream>
#include <typeindex>
#include <vector>

// Tests that structures captured as the recorder captures them come back as the driver
// takes them, without a Level Zero driver. Handles and addresses are made-up numbers;
// nothing reads through them.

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

// The handle of a key is HANDLE_BASE plus the key, the address of an address is moved by
// ADDRESS_OFFSET.
class TestResolver : public ArgumentResolver {
public:
  void* ResolveHandle(std::type_index type, GITSKey key) override {
    Types.push_back(type);
    return key == 0 ? nullptr : reinterpret_cast<void*>(HANDLE_BASE + key);
  }

  void* ResolveAddress(uint64_t address) override {
    return address == 0 ? nullptr
                        : reinterpret_cast<void*>(static_cast<uintptr_t>(address + ADDRESS_OFFSET));
  }

  std::vector<std::type_index> Types;
};

void TestModuleDescriptor() {
  const uint8_t module[] = {1, 2, 3, 4, 5};
  ze_module_desc_t desc{ZE_STRUCTURE_TYPE_MODULE_DESC};
  desc.format = ZE_MODULE_FORMAT_IL_SPIRV;
  desc.inputSize = sizeof(module);
  desc.pInputModule = module;
  desc.pBuildFlags = "-g";
  const Structure<ze_module_desc_t> arg(desc, CaptureScope::All);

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

} // namespace

} // namespace gits::levelzero

int main() {
  using namespace gits::levelzero;
  TestModuleDescriptor();
  TestChain();
  TestHandlesAndAddresses();
  TestWrittenStructure();
  TestArraysWithoutElements();
  if (g_Failures != 0) {
    std::cout << g_Failures << " check(s) failed" << std::endl;
    return 1;
  }
  std::cout << "All checks passed" << std::endl;
  return 0;
}
