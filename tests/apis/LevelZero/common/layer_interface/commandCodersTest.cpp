// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandCodersTest.h"

#include "commandsAuto.h"
#include "commandsCustom.h"

#include <catch2/catch_test_macros.hpp>

#include <cstdlib>
#include <cstring>
#include <limits>
#include <map>
#include <stdexcept>
#include <string>
#include <typeindex>
#include <vector>

// Tests the layout of the Level Zero commands in a stream without a Level Zero driver: how
// the argument classes copy what the application passes, what their coders write, and that
// every command enabled for capture is decoded as it was encoded.

namespace gits::levelzero {

namespace {

template <typename ArgumentT>
ArgumentT DecodeArgument(const std::vector<char>& encoded, bool& consumedAll) {
  ArgumentT arg;
  DecodeCursor src(encoded.data(), encoded.size());
  Decode(src, arg);
  consumedAll = src.Remaining() == 0;
  return arg;
}

// The bytes of `values`, one after another.
template <typename... Ts>
std::vector<char> Bytes(const Ts&... values) {
  std::vector<char> bytes;
  const auto append = [&bytes](const auto& value) {
    const char* begin = reinterpret_cast<const char*>(&value);
    bytes.insert(bytes.end(), begin, begin + sizeof(value));
  };
  (append(values), ...);
  return bytes;
}

std::vector<char> Join(std::initializer_list<std::vector<char>> parts) {
  std::vector<char> bytes;
  for (const std::vector<char>& part : parts) {
    bytes.insert(bytes.end(), part.begin(), part.end());
  }
  return bytes;
}

std::vector<char> Text(const std::string& text) {
  return std::vector<char>(text.begin(), text.end());
}

constexpr uint8_t ABSENT = 0;
constexpr uint8_t PRESENT = 1;

// Whether `callable` throws a std::runtime_error whose message contains `text`.
template <typename Callable>
bool Refuses(Callable&& callable, const char* text) {
  try {
    callable();
  } catch (const std::runtime_error& error) {
    return std::string(error.what()).find(text) != std::string::npos;
  }
  return false;
}

TEST_CASE("Level Zero command coders: values and handles", "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "values and handles";
  test.Check(name, "a value is its bytes",
             EncodeArgument(Argument<uint32_t>(0x01020304)) == Bytes(uint32_t{0x01020304}));
  HandleArgument<ze_context_handle_t> handle(
      reinterpret_cast<ze_context_handle_t>(uintptr_t{0x1234}));
  handle.Key = 77;
  test.Check(name, "a handle is its key", EncodeArgument(handle) == Bytes(GITSKey{77}));
  bool consumedAll = false;
  const auto decoded =
      DecodeArgument<HandleArgument<ze_context_handle_t>>(EncodeArgument(handle), consumedAll);
  test.Check(name, "a decoded handle has its key and no handle",
             consumedAll && Equal(handle, decoded));
  test.Check(name, "a pointer value is 64 bits wide",
             EncodeArgument(PointerArgument(0x1234)) == Bytes(uint64_t{0x1234}));
  test.Check(name, "an address is 64 bits wide",
             EncodeArgument(MemoryArgument(reinterpret_cast<const void*>(uintptr_t{0x2040}))) ==
                 Bytes(uint64_t{0x2040}));
}

TEST_CASE("Level Zero command coders: output pointers", "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "output pointers";
  const zeMemAllocHostCommand absent(1, nullptr, nullptr, 64, 0, nullptr);
  test.Check(name, "a missing allocation output", EncodeArgument(absent.m_pptr) == Bytes(ABSENT));
  void* slot = reinterpret_cast<void*>(uintptr_t{0x2040});
  const zeMemAllocHostCommand failed(1, nullptr, nullptr, 64, 0, &slot);
  test.Check(name, "a failed call keeps the slot but not its old contents",
             EncodeArgument(failed.m_pptr) == Bytes(PRESENT, uint64_t{0}));
  zeModuleGetFunctionPointerCommand function(1, nullptr, "f", &slot);
  function.CaptureWritten(&slot);
  test.Check(name, "a returned function",
             EncodeArgument(function.m_pfnFunction) == Bytes(PRESENT, uint64_t{0x2040}));
  slot = nullptr;
  function.CaptureWritten(&slot);
  bool consumed = false;
  const auto decoded =
      DecodeArgument<OutputPointerArgument>(EncodeArgument(function.m_pfnFunction), consumed);
  test.Check(name, "a null result still has an output slot",
             consumed && decoded.HasValue && decoded.Value == 0);
}

TEST_CASE("Level Zero command coders: arrays", "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "arrays";
  const uint32_t numbers[] = {7, 8, 9};
  const uint32_t* none = nullptr;
  test.Check(name, "a null pointer is one byte",
             EncodeArgument(ArrayArgument<uint32_t>(none, 3)) == Bytes(ABSENT));
  test.Check(name, "no elements differ from a null pointer",
             EncodeArgument(ArrayArgument<uint32_t>(numbers, 0)) == Bytes(PRESENT, uint64_t{0}));
  test.Check(name, "elements follow their count",
             EncodeArgument(ArrayArgument<uint32_t>(numbers, 3)) ==
                 Bytes(PRESENT, uint64_t{3}, uint32_t{7}, uint32_t{8}, uint32_t{9}));
  const size_t sizes[] = {1, size_t{0x100000000ull}};
  test.Check(name, "sizes are 64 bits wide each",
             EncodeArgument(ArrayArgument<uint64_t>(sizes, 2)) ==
                 Bytes(PRESENT, uint64_t{2}, uint64_t{1}, uint64_t{0x100000000ull}));
  test.Check(name, "text keeps its terminator",
             EncodeArgument(ArrayArgument<char>("ab", NullTerminated)) ==
                 Join({Bytes(PRESENT, uint64_t{3}), Text(std::string("ab\0", 3))}));
  test.Check(name, "a pointer the command writes through is only present before the call",
             EncodeArgument(ArrayArgument<uint32_t>(Presence, numbers)) ==
                     Bytes(PRESENT, uint64_t{0}) &&
                 EncodeArgument(ArrayArgument<uint32_t>(Presence, nullptr)) == Bytes(ABSENT));

  const ze_event_handle_t events[] = {reinterpret_cast<ze_event_handle_t>(uintptr_t{0x10}),
                                      reinterpret_cast<ze_event_handle_t>(uintptr_t{0x20})};
  HandleArrayArgument<ze_event_handle_t> handles(events, 2);
  test.Check(name, "handles get a key each", handles.Key.size() == 2);
  handles.Key = {5, 6};
  test.Check(name, "handles are their keys",
             EncodeArgument(handles) == Bytes(PRESENT, uint64_t{2}, GITSKey{5}, GITSKey{6}));

  const char* names[] = {"a", nullptr};
  test.Check(name, "texts the driver owns keep their terminators, a null one is absent",
             EncodeArgument(StringArrayArgument(names, 2)) ==
                 Join({Bytes(PRESENT, uint64_t{2}, PRESENT, uint64_t{2}),
                       Text(std::string("a\0", 2)), Bytes(ABSENT)}));
  const void* addresses[] = {reinterpret_cast<const void*>(uintptr_t{0x2000}), nullptr};
  test.Check(name, "addresses are 64 bits wide each",
             EncodeArgument(MemoryArrayArgument(addresses, 2)) ==
                 Bytes(PRESENT, uint64_t{2}, uint64_t{0x2000}, uint64_t{0}));
}

TEST_CASE("Level Zero command coders: structures", "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "structures";
  const ze_group_count_t groups = {4, 5, 6};
  const StructArrayArgument<ze_group_count_t> plain(&groups, 1, CaptureScope::All);
  test.Check(name, "a structure of numbers only is its bytes",
             EncodeArgument(plain) == Bytes(PRESENT, uint64_t{1}, groups));

  ze_module_desc_t desc{};
  desc.stype = ZE_STRUCTURE_TYPE_MODULE_DESC;
  desc.format = ZE_MODULE_FORMAT_IL_SPIRV;
  const uint8_t module[] = {1, 2, 3};
  desc.inputSize = sizeof(module);
  desc.pInputModule = module;
  desc.pBuildFlags = "-g";
  const Structure<ze_module_desc_t> captured(desc, CaptureScope::All);
  test.Check(name, "members are copied: the bytes of the module and the build flags",
             captured.m_pInputModule.Data == std::vector<uint8_t>{1, 2, 3} &&
                 captured.m_pBuildFlags.Data.size() == 3 && !captured.m_pConstants.HasValue);
  test.Check(name, "members are laid out in their order",
             EncodeArgument(captured) ==
                 Join({Bytes(ZE_STRUCTURE_TYPE_MODULE_DESC, ABSENT, ZE_MODULE_FORMAT_IL_SPIRV,
                             uint64_t{3}, PRESENT, uint64_t{3}, uint8_t{1}, uint8_t{2}, uint8_t{3},
                             PRESENT, uint64_t{3}),
                       Text(std::string("-g\0", 3)), Bytes(ABSENT)}));

  ze_module_constants_t constants{};
  desc.pConstants = &constants;
  test.Check(name, "a module without specialization constants is captured",
             Structure<ze_module_desc_t>(desc, CaptureScope::All).m_pConstants.HasValue);
}

// A SPIR-V module with the specialization constants 7 (a 32-bit integer), 3 (a boolean) and
// 9 (a 64-bit floating-point number).
std::vector<uint32_t> SpirvWithConstants() {
  return {0x07230203, 0x00010000, 0, 20, 0,
          // OpDecorate SpecId, and a decoration of another kind.
          0x00040047, 10, 1, 7, 0x00040047, 11, 1, 3, 0x00040047, 12, 1, 9, 0x00040047, 13, 33, 0,
          // OpTypeInt 32, OpTypeBool, OpTypeFloat 64.
          0x00040015, 1, 32, 0, 0x00020014, 2, 0x00030016, 3, 64,
          // OpSpecConstant, OpSpecConstantTrue, OpSpecConstant.
          0x00040032, 1, 10, 5, 0x00030030, 2, 11, 0x00050032, 3, 12, 0, 0};
}

TEST_CASE("Level Zero command coders: specialization constants", "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "specialization constants";
  const std::vector<uint32_t> spirv = SpirvWithConstants();
  const auto* bytes = reinterpret_cast<const uint8_t*>(spirv.data());
  const size_t size = spirv.size() * sizeof(uint32_t);
  test.Check(name, "the sizes of the types of the constants",
             SpecializationConstantSizes(bytes, size) ==
                 std::map<uint32_t, size_t>{{3, 1}, {7, 4}, {9, 8}});
  test.Check(name, "an instruction past the end is refused",
             Refuses([&] { SpecializationConstantSizes(bytes, size - sizeof(uint32_t)); },
                     "does not fit"));
  std::vector<uint32_t> swapped = spirv;
  swapped[0] = 0x03022307;
  test.Check(name, "another byte order is refused",
             Refuses(
                 [&] {
                   SpecializationConstantSizes(reinterpret_cast<const uint8_t*>(swapped.data()),
                                               size);
                 },
                 "magic number"));

  const uint32_t ids[] = {7, 3, 9};
  const int32_t integer = -2;
  const uint8_t boolean = 1;
  const double number = 2.5;
  const void* values[] = {&integer, &boolean, &number};
  const ze_module_constants_t constants{3, ids, values};
  ze_module_desc_t desc{ZE_STRUCTURE_TYPE_MODULE_DESC};
  desc.format = ZE_MODULE_FORMAT_IL_SPIRV;
  desc.inputSize = size;
  desc.pInputModule = bytes;
  desc.pConstants = &constants;
  const Structure<ze_module_desc_t> captured(desc, CaptureScope::All);
  const ModuleConstantsArgument& arg = captured.m_pConstants;
  test.Check(name, "each value has the size of its constant",
             arg.Ids == std::vector<uint32_t>{7, 3, 9} && arg.Values.size() == 3 &&
                 arg.Values[0].Data.size() == 4 && arg.Values[1].Data.size() == 1 &&
                 arg.Values[2].Data.size() == 8 &&
                 std::memcmp(arg.Values[0].Data.data(), &integer, 4) == 0 &&
                 arg.Values[1].Data[0] == 1 &&
                 std::memcmp(arg.Values[2].Data.data(), &number, 8) == 0);
  test.Check(
      name, "the values are laid out after their identifiers",
      EncodeArgument(arg) ==
          Join({Bytes(PRESENT, uint64_t{3}, uint32_t{7}, PRESENT, uint64_t{4}, integer, uint32_t{3},
                      PRESENT, uint64_t{1}, boolean, uint32_t{9}, PRESENT, uint64_t{8}, number)}));

  const uint32_t unknownIds[] = {7, 8};
  const ze_module_constants_t unknown{2, unknownIds, values};
  desc.pConstants = &unknown;
  test.Check(
      name, "a constant the module does not have is refused",
      Refuses([&] { (void)Structure<ze_module_desc_t>(desc, CaptureScope::All); }, "constant 8"));
  desc.pConstants = &constants;
  desc.format = ZE_MODULE_FORMAT_NATIVE;
  test.Check(
      name, "constants of a native module are refused",
      Refuses([&] { (void)Structure<ze_module_desc_t>(desc, CaptureScope::All); }, "not SPIR-V"));
}

TEST_CASE("Level Zero command coders: module programs", "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "module programs";
  const std::vector<uint32_t> spirv = SpirvWithConstants();
  const auto* withConstants = reinterpret_cast<const uint8_t*>(spirv.data());
  const uint8_t other[] = {1, 2, 3};
  const uint8_t* modules[] = {other, withConstants};
  const size_t sizes[] = {sizeof(other), spirv.size() * sizeof(uint32_t)};
  const char* flags[] = {nullptr, "-g"};
  const uint32_t ids[] = {9};
  const double number = 2.5;
  const void* values[] = {&number};
  const ze_module_constants_t constants{1, ids, values};
  const ze_module_constants_t* perModule[] = {nullptr, &constants};
  ze_module_program_exp_desc_t program{ZE_STRUCTURE_TYPE_MODULE_PROGRAM_EXP_DESC};
  program.count = 2;
  program.inputSizes = sizes;
  program.pInputModules = modules;
  program.pBuildFlags = flags;
  program.pConstants = perModule;
  const Structure<ze_module_program_exp_desc_t> captured(program, CaptureScope::All);
  const auto& inputs = captured.m_pInputModules;
  test.Check(name, "each module with its size",
             inputs.HasValue && inputs.Modules.size() == 2 &&
                 inputs.Modules[0].Data == std::vector<uint8_t>(other, other + 3) &&
                 inputs.Modules[1].Data.size() == sizes[1]);
  test.Check(name, "the build flags of each module",
             captured.m_pBuildFlags.HasValue && captured.m_pBuildFlags.Value.size() == 2 &&
                 !captured.m_pBuildFlags.Value[0].HasValue &&
                 captured.m_pBuildFlags.Value[1].Data == std::vector<char>{'-', 'g', '\0'});
  const auto& programConstants = captured.m_pConstants;
  test.Check(name, "the constants of each module, sized by that module",
             programConstants.HasValue && programConstants.Modules.size() == 2 &&
                 !programConstants.Modules[0].HasValue &&
                 programConstants.Modules[1].Ids == std::vector<uint32_t>{9} &&
                 programConstants.Modules[1].Values[0].Data.size() == 8);

  const ze_module_constants_t* misplaced[] = {&constants, nullptr};
  program.pConstants = misplaced;
  test.Check(
      name, "constants of a module that is not SPIR-V are refused",
      Refuses([&] { (void)Structure<ze_module_program_exp_desc_t>(program, CaptureScope::All); },
              "is not a sequence of words"));
  program.pConstants = nullptr;
  program.inputSizes = nullptr;
  test.Check(
      name, "modules without their sizes are refused",
      Refuses([&] { (void)Structure<ze_module_program_exp_desc_t>(program, CaptureScope::All); },
              "without their sizes"));
}

TEST_CASE("Level Zero command coders: chains", "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "chains";
  ze_device_luid_ext_properties_t luid{};
  luid.stype = ZE_STRUCTURE_TYPE_DEVICE_LUID_EXT_PROPERTIES;
  luid.nodeMask = 3;
  ze_device_properties_t properties{};
  properties.stype = ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES;
  properties.pNext = &luid;
  properties.deviceId = 0x56;

  using LuidNode = ChainNodeOf<ze_device_luid_ext_properties_t>;
  const Structure<ze_device_properties_t> written(properties, CaptureScope::All);
  const auto* node = dynamic_cast<const LuidNode*>(written.m_pNext.Next.get());
  test.Check(name, "a chained structure is copied as the structure of its type",
             node != nullptr && node->Value.m_nodeMask.Value == 3 &&
                 node->GetType() == ZE_STRUCTURE_TYPE_DEVICE_LUID_EXT_PROPERTIES &&
                 written.m_deviceId.Value == 0x56);
  bool consumedAll = false;
  const auto decoded =
      DecodeArgument<Structure<ze_device_properties_t>>(EncodeArgument(written), consumedAll);
  test.Check(name, "a chain is decoded by the types of its structures",
             consumedAll && Equal(written, decoded) &&
                 dynamic_cast<const LuidNode*>(decoded.m_pNext.Next.get()) != nullptr);
  const Structure<ze_device_properties_t> copy = written;
  test.Check(name, "a copy holds a copy of the chain",
             copy.m_pNext.Next != nullptr &&
                 copy.m_pNext.Next.get() != written.m_pNext.Next.get() && Equal(copy, written));

  const Structure<ze_device_properties_t> read(properties, CaptureScope::Read);
  test.Check(name, "before the call, only what the command reads is copied",
             read.m_pNext.Next != nullptr && read.m_deviceId.Value == 0);

  // Before zesDeviceGetProperties, the members it writes may hold anything, such as the
  // pNext of the nested structure it fills.
  zes_device_properties_t sysman{};
  sysman.stype = ZES_STRUCTURE_TYPE_DEVICE_PROPERTIES;
  sysman.core.pNext = reinterpret_cast<void*>(uintptr_t{0x10});
  const Structure<zes_device_properties_t> sysmanRead(sysman, CaptureScope::Read);
  test.Check(name, "a nested structure the command writes is not read before the call",
             sysmanRead.m_core.m_pNext.Next == nullptr);

  ze_device_properties_t unknown{};
  unknown.stype = ZE_STRUCTURE_TYPE_DEVICE_PROPERTIES;
  uint32_t unknownType = 0x7FFFFFF0;
  unknown.pNext = &unknownType;
  test.Check(name, "a structure of a type GITS does not know is refused",
             Refuses([&] { (void)Structure<ze_device_properties_t>(unknown, CaptureScope::All); },
                     "0x7FFFFFF0 of ze_structure_type_t"));
  ze_external_memory_import_fd_t fd{};
  fd.stype = ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMPORT_FD;
  ze_device_mem_alloc_desc_t alloc{};
  alloc.stype = ZE_STRUCTURE_TYPE_DEVICE_MEM_ALLOC_DESC;
  alloc.pNext = &fd;
  using AllocDesc = Structure<ze_device_mem_alloc_desc_t>;
  test.Check(name, "a structure GITS does not capture is refused by its name",
             Refuses([&] { (void)AllocDesc(alloc, CaptureScope::All); },
                     "ze_external_memory_import_fd_t"));
  ze_external_memmap_sysmem_ext_desc_t mapping{ZE_STRUCTURE_TYPE_EXTERNAL_MEMMAP_SYSMEM_EXT_DESC};
  ze_host_mem_alloc_desc_t host{ZE_STRUCTURE_TYPE_HOST_MEM_ALLOC_DESC, &mapping};
  test.Check(name, "an external system buffer is refused during host allocation capture",
             Refuses([&] { (void)Structure<ze_host_mem_alloc_desc_t>(host, CaptureScope::Read); },
                     "ze_external_memmap_sysmem_ext_desc_t"));
  test.Check(name, "a stream with a structure of a type GITS does not know is refused",
             Refuses(
                 [] {
                   bool consumedAll = false;
                   DecodeArgument<ChainArgument<ze_structure_type_t>>(
                       Bytes(PRESENT, uint32_t{0x7FFFFFF0}), consumedAll);
                 },
                 "does not know"));
}

// Gives each object it visits the key of its handle and keeps the types it saw.
class KeyFromHandle : public HandleVisitor {
public:
  void Visit(std::type_index type, const void* handle, GITSKey& key) override {
    Types.push_back(type);
    key = reinterpret_cast<uintptr_t>(handle);
  }

  std::vector<std::type_index> Types;
};

TEST_CASE("Level Zero command coders: handle visitor", "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "handle visitor";
  ze_runtime_requirements_module_desc_t requirements{};
  requirements.stype = ZE_STRUCTURE_TYPE_RUNTIME_REQUIREMENTS_MODULE_DESC;
  requirements.requirementsSrc = reinterpret_cast<ze_module_handle_t>(uintptr_t{0x40});
  ChainArgument<ze_structure_type_t> chain(&requirements, CaptureScope::All);
  KeyFromHandle visitor;
  VisitHandles(visitor, chain);
  using RequirementsNode = ChainNodeOf<ze_runtime_requirements_module_desc_t>;
  const auto* node = dynamic_cast<const RequirementsNode*>(chain.Next.get());
  test.Check(name, "an object in a chain is visited with its type",
             node != nullptr && node->Value.m_requirementsSrc.Key == 0x40 &&
                 visitor.Types == std::vector<std::type_index>{typeid(ze_module_handle_t)});

  const ze_event_handle_t events[] = {reinterpret_cast<ze_event_handle_t>(uintptr_t{0x10}),
                                      reinterpret_cast<ze_event_handle_t>(uintptr_t{0x20})};
  HandleArrayArgument<ze_event_handle_t> handles(events, 2);
  VisitHandles(visitor, handles);
  test.Check(name, "every object of an array is visited",
             handles.Key == std::vector<GITSKey>{0x10, 0x20});
}

TEST_CASE("Level Zero command coders: kernel timestamps results", "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "kernel timestamps results";
  ze_kernel_timestamp_result_t kernel[2]{};
  kernel[1].global.kernelEnd = 9;
  ze_synchronized_timestamp_result_ext_t synchronized[2]{};
  ze_event_query_kernel_timestamps_results_ext_properties_t results{};
  results.stype = ZE_STRUCTURE_TYPE_EVENT_QUERY_KERNEL_TIMESTAMPS_RESULTS_EXT_PROPERTIES;
  results.pKernelTimestampsBuffer = kernel;
  results.pSynchronizedTimestampsBuffer = synchronized;
  uint32_t count = 2;
  const KernelTimestampsResultsArgument before(&results, &count, CaptureScope::Read);
  test.Check(name, "before the call, the buffers are only present",
             before.HasValue && before.KernelTimestamps.HasValue &&
                 before.KernelTimestamps.Data.empty() && before.SynchronizedTimestamps.HasValue);
  const KernelTimestampsResultsArgument after(&results, &count, CaptureScope::All);
  test.Check(name, "after the call, the buffers hold the results the command wrote",
             after.KernelTimestamps.Data.size() == 2 &&
                 after.KernelTimestamps.Data[1].global.kernelEnd == 9 &&
                 after.SynchronizedTimestamps.Data.size() == 2);
  bool consumedAll = false;
  const auto decoded =
      DecodeArgument<KernelTimestampsResultsArgument>(EncodeArgument(after), consumedAll);
  test.Check(name, "decoded as encoded", consumedAll && Equal(after, decoded));
}

TEST_CASE("Level Zero command coders: kernel argument values", "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "kernel argument values";
  const uint32_t number = 5;
  test.Check(name, "a value is its bytes, then no object",
             EncodeArgument(KernelArgumentValue(&number, sizeof(number), CaptureScope::Read)) ==
                 Join({Bytes(PRESENT, uint64_t{4}, number), Bytes(uint8_t{0})}));
  const auto image = reinterpret_cast<ze_image_handle_t>(uintptr_t{0x7000});
  KernelArgumentValue imageArg(&image, sizeof(image), CaptureScope::Read);
  test.Check(name, "the handle the bytes hold", imageArg.Handle() == image);
  test.Check(name, "no handle in bytes of another size",
             KernelArgumentValue(&number, sizeof(number), CaptureScope::Read).Handle() == nullptr);
  imageArg.Object = KernelArgumentObject::Image;
  imageArg.Key = 9;
  test.Check(name, "an object is its bytes, its kind and its key",
             EncodeArgument(imageArg) ==
                 Bytes(PRESENT, uint64_t{8}, uintptr_t{0x7000}, uint8_t{1}, GITSKey{9}));
  bool consumedAll = false;
  const auto decoded = DecodeArgument<KernelArgumentValue>(EncodeArgument(imageArg), consumedAll);
  test.Check(name, "decoded as encoded",
             consumedAll && decoded.Object == KernelArgumentObject::Image && decoded.Key == 9 &&
                 decoded.Handle() == image);
  const auto decodeUnknownKind = [] {
    bool consumed = false;
    DecodeArgument<KernelArgumentValue>(Bytes(ABSENT, uint8_t{3}), consumed);
  };
  test.Check(name, "an object of an unknown kind is refused",
             Refuses(decodeUnknownKind, "kernel argument"));
}

template <typename T>
bool Truncated(const std::vector<char>& bytes) {
  return Refuses(
      [&] {
        DecodeCursor src(bytes.data(), bytes.size());
        T decoded;
        Decode(src, decoded);
      },
      "truncated command payload");
}

TEST_CASE("Level Zero command coders: unsupported command", "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "unsupported command";
  UnsupportedCommand command(7, "zeCommandListAppendHostFunction");
  command.m_Key = 3;
  const UnsupportedCommandSerializer serializer(command);
  const std::vector<char> bytes(serializer.Data(), serializer.Data() + serializer.Size());
  test.Check(name, "key, thread, length of the name and the name",
             bytes == Join({Bytes(uint64_t{3}, uint32_t{7}, uint64_t{31}),
                            Text("zeCommandListAppendHostFunction")}));
  test.Check(name, "identifier",
             serializer.Id() == 0x110001 &&
                 command.GetId() == CommandId::ID_META_UNSUPPORTED_COMMAND);

  UnsupportedCommand decoded;
  DecodeCursor src(bytes.data(), bytes.size());
  Decode(src, decoded);
  test.Check(name, "decoded as encoded",
             decoded.m_Key == 3 && decoded.m_ThreadId == 7 &&
                 decoded.m_Name == "zeCommandListAppendHostFunction");
  test.Check(name, "a name longer than the payload is refused",
             Truncated<UnsupportedCommand>(Bytes(uint64_t{3}, uint32_t{7}, uint64_t{2}, 'a')));
}

TEST_CASE("Level Zero command coders: memory update command", "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "memory update command";
  MemoryUpdateCommand command(7);
  command.m_Key = 3;
  command.m_Address = 0x10000;
  command.m_Regions.push_back({8, 2});
  command.m_Regions.push_back({4096, 1});
  command.m_Data = {0xA1, 0xA2, 0xB1};
  const MemoryUpdateCommandSerializer serializer(command);
  const std::vector<char> bytes(serializer.Data(), serializer.Data() + serializer.Size());
  test.Check(name, "key, thread, address, then each region with its offset and bytes",
             bytes == Bytes(uint64_t{3}, uint32_t{7}, uint64_t{0x10000}, uint64_t{2}, uint64_t{8},
                            uint64_t{2}, uint8_t{0xA1}, uint8_t{0xA2}, uint64_t{4096}, uint64_t{1},
                            uint8_t{0xB1}));
  test.Check(name, "identifier",
             serializer.Id() == 0x110002 && command.GetId() == CommandId::ID_META_MEMORY_UPDATE);

  MemoryUpdateCommand decoded;
  DecodeCursor src(bytes.data(), bytes.size());
  Decode(src, decoded);
  test.Check(name, "decoded as encoded",
             decoded.m_Key == 3 && decoded.m_ThreadId == 7 && decoded.m_Address == 0x10000 &&
                 decoded.m_Regions.size() == 2 && decoded.m_Regions[0].Offset == 8 &&
                 decoded.m_Regions[0].Size == 2 && decoded.m_Regions[1].Offset == 4096 &&
                 decoded.m_Regions[1].Size == 1 &&
                 decoded.m_Data == std::vector<uint8_t>{0xA1, 0xA2, 0xB1});
  test.Check(name, "missing region headers are refused",
             Truncated<MemoryUpdateCommand>(
                 Bytes(uint64_t{3}, uint32_t{7}, uint64_t{0x10000}, uint64_t{1000000})));
  test.Check(name, "a truncated last region is refused",
             Truncated<MemoryUpdateCommand>({bytes.begin(), bytes.end() - 1}));
}

TEST_CASE("Level Zero command coders: blocking call returned command",
          "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "blocking call returned command";
  BlockingCallReturnedCommand command(7, 41);
  command.m_Key = 45;
  const BlockingCallReturnedCommandSerializer serializer(command);
  const std::vector<char> bytes(serializer.Data(), serializer.Data() + serializer.Size());
  test.Check(name, "key, thread and the key of the call",
             bytes == Bytes(uint64_t{45}, uint32_t{7}, uint64_t{41}));
  test.Check(name, "identifier",
             serializer.Id() == 0x110003 &&
                 command.GetId() == CommandId::ID_META_BLOCKING_CALL_RETURNED);

  BlockingCallReturnedCommand decoded;
  DecodeCursor src(bytes.data(), bytes.size());
  Decode(src, decoded);
  test.Check(name, "decoded as encoded",
             decoded.m_Key == 45 && decoded.m_ThreadId == 7 && decoded.m_CallKey == 41);
  test.Check(name, "a partial call key is refused",
             Truncated<BlockingCallReturnedCommand>({bytes.begin(), bytes.end() - 1}));
}

TEST_CASE("Level Zero command coders: counts", "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  const char* name = "counts";
  const uint64_t tooMany = std::numeric_limits<uint64_t>::max();
  test.Check(name, "more elements than fit into memory are refused",
             Refuses(
                 [&] {
                   bool consumedAll = false;
                   DecodeArgument<ArrayArgument<uint32_t>>(Bytes(PRESENT, tooMany), consumedAll);
                 },
                 "more than fit into memory"));
  test.Check(name, "a count must fit the payload before resizing",
             Truncated<ArrayArgument<uint32_t>>(Bytes(PRESENT, uint64_t{1000000})));
  test.Check(name, "a partial structure is refused",
             Truncated<Structure<ze_group_count_t>>(Bytes(uint32_t{1})));
  test.Check(name, "a structure array needs space for every element",
             Truncated<StructArrayArgument<ze_group_count_t>>(
                 Bytes(PRESENT, uint64_t{2}, ze_group_count_t{})));
  test.Check(name, "a nested array cannot extend past the payload",
             Truncated<StringArrayArgument>(Bytes(PRESENT, uint64_t{1}, PRESENT, uint64_t{1})));
  test.Check(name, "a partial chain type is refused",
             Truncated<ChainArgument<ze_structure_type_t>>(Bytes(PRESENT, uint8_t{0})));
  test.Check(name, "each constant needs an identifier and a value flag",
             Truncated<ModuleConstantsArgument>(Bytes(PRESENT, uint64_t{1}, uint32_t{5})));
}

TEST_CASE("Level Zero command coders: round trips of every captured command",
          "[LevelZero][commandCoders]") {
  CoderTest test(20261211);
  // Every pass fills the commands with other arguments.
  for (unsigned pass = 0; pass < 100; ++pass) {
    CAPTURE(pass);
    const unsigned commands = RunCommandRoundTrips(test);
    REQUIRE(commands > 0);
  }
}

} // namespace

} // namespace gits::levelzero
