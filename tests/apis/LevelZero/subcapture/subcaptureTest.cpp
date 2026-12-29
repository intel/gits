// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

// Checks which commands the state restore of a subcapture writes. It needs no Level Zero
// driver. A process writes one subcapture, so CTest runs each case in a process of its own.

#include "argumentCoders.h"
#include "commandCodersAuto.h"
#include "commandsCustom.h"
#include "stateRestorer.h"
#include "stateTracker.h"
#include "streamFile.h"
#include "subcaptureLayer.h"

#include <catch2/catch_test_macros.hpp>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <filesystem>
#include <map>
#include <string>
#include <vector>

using namespace gits;
using namespace gits::levelzero;

namespace {

template <typename T>
T H(uintptr_t value) {
  return reinterpret_cast<T>(value);
}

// The addresses of the stream and the memory of the replay at them.
constexpr uint64_t HOST = 0x1000;
constexpr uint64_t DEVICE = 0x2000;
constexpr uint64_t FREED = 0x3000;
constexpr uint64_t PLAIN = 0x4000;

struct Fake {
  std::map<uint64_t, std::vector<uint8_t>> Memory;
  std::vector<uint8_t> Staging;
  std::map<ze_event_handle_t, ze_result_t> Events;
  ze_result_t Fence{ZE_RESULT_SUCCESS};
  std::vector<uint8_t> Binary;
  unsigned Lists{};
  std::vector<ze_device_handle_t> ListDevices;
  unsigned Destroyed{};
  unsigned Freed{};
} g_Fake;

ze_result_t ZE_APICALL ListSynchronize(ze_command_list_handle_t, uint64_t) {
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL QueueSynchronize(ze_command_queue_handle_t, uint64_t) {
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL EventQueryStatus(ze_event_handle_t event) {
  return g_Fake.Events[event];
}

ze_result_t ZE_APICALL ModuleGetNativeBinary(ze_module_handle_t, size_t* size, uint8_t* binary) {
  *size = g_Fake.Binary.size();
  if (binary != nullptr) {
    std::memcpy(binary, g_Fake.Binary.data(), g_Fake.Binary.size());
  }
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL ListCreateImmediate(ze_context_handle_t,
                                           ze_device_handle_t device,
                                           const ze_command_queue_desc_t*,
                                           ze_command_list_handle_t* list) {
  g_Fake.ListDevices.push_back(device);
  *list = H<ze_command_list_handle_t>(0x900 + ++g_Fake.Lists);
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL FenceQueryStatus(ze_fence_handle_t) {
  return g_Fake.Fence;
}

ze_result_t ZE_APICALL ListCreate(ze_context_handle_t,
                                  ze_device_handle_t,
                                  const ze_command_list_desc_t*,
                                  ze_command_list_handle_t* list) {
  *list = H<ze_command_list_handle_t>(0x900 + ++g_Fake.Lists);
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL ListDestroy(ze_command_list_handle_t) {
  ++g_Fake.Destroyed;
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL AppendMemoryCopy(ze_command_list_handle_t,
                                        void* destination,
                                        const void* source,
                                        size_t size,
                                        ze_event_handle_t,
                                        uint32_t,
                                        ze_event_handle_t*) {
  std::memcpy(destination, source, size);
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL MemAllocHost(
    ze_context_handle_t, const ze_host_mem_alloc_desc_t*, size_t size, size_t, void** memory) {
  g_Fake.Staging.resize(size);
  *memory = g_Fake.Staging.data();
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL MemFree(ze_context_handle_t, void*) {
  ++g_Fake.Freed;
  return ZE_RESULT_SUCCESS;
}

RestoreDriver Driver() {
  RestoreDriver driver;
  driver.zeCommandListHostSynchronize = &ListSynchronize;
  driver.zeCommandQueueSynchronize = &QueueSynchronize;
  driver.zeEventQueryStatus = &EventQueryStatus;
  driver.zeFenceQueryStatus = &FenceQueryStatus;
  driver.zeCommandListCreate = &ListCreate;
  driver.zeModuleGetNativeBinary = &ModuleGetNativeBinary;
  driver.zeCommandListCreateImmediate = &ListCreateImmediate;
  driver.zeCommandListDestroy = &ListDestroy;
  driver.zeCommandListAppendMemoryCopy = &AppendMemoryCopy;
  driver.zeMemAllocHost = &MemAllocHost;
  driver.zeMemFree = &MemFree;
  return driver;
}

ReplayMemory Memory() {
  ReplayMemory memory;
  memory.Find = [](uint64_t recorded) -> void* {
    const auto found = g_Fake.Memory.find(recorded);
    return found != g_Fake.Memory.end() ? found->second.data() : nullptr;
  };
  // A byte of 0xEE stands for an address of the replay, 0xAA for that of the stream.
  memory.RecordedAddresses = [](uint8_t* data, size_t size, uint64_t, size_t*) {
    for (size_t i = 0; i < size; ++i) {
      if (data[i] == 0xEE) {
        data[i] = 0xAA;
      }
    }
  };
  memory.PlainMemory = [] {
    std::vector<std::tuple<uint64_t, const void*, size_t>> ranges;
    if (const auto found = g_Fake.Memory.find(PLAIN); found != g_Fake.Memory.end()) {
      ranges.emplace_back(PLAIN, found->second.data(), 4);
    }
    return ranges;
  };
  return memory;
}

// The native binary of a module, an ELF file with a section of each of the names.
std::vector<uint8_t> Elf(const std::vector<std::string>& sections) {
  std::string names(1, '\0');
  std::vector<uint32_t> offsets;
  for (const std::string& section : sections) {
    offsets.push_back(static_cast<uint32_t>(names.size()));
    names += section + '\0';
  }
  const uint64_t tableOffset = 64;
  const uint64_t headers = tableOffset + names.size();
  const size_t count = sections.size() + 2;
  std::vector<uint8_t> binary(static_cast<size_t>(headers) + count * 64);
  std::memcpy(binary.data(),
              "\x7f"
              "ELF\x02",
              5);
  const auto write = [&](size_t offset, auto value) {
    std::memcpy(binary.data() + offset, &value, sizeof(value));
  };
  write(0x28, headers);
  write(0x3A, uint16_t{64});
  write(0x3C, static_cast<uint16_t>(count));
  write(0x3E, static_cast<uint16_t>(count - 1));
  std::memcpy(binary.data() + tableOffset, names.data(), names.size());
  for (size_t i = 0; i < sections.size(); ++i) {
    const size_t header = static_cast<size_t>(headers) + (i + 1) * 64;
    write(header, offsets[i]);
    write(header + 0x20, uint64_t{16});
  }
  const size_t table = static_cast<size_t>(headers) + (count - 1) * 64;
  write(table + 0x18, tableOffset);
  write(table + 0x20, static_cast<uint64_t>(names.size()));
  return binary;
}

// Gives the tracker commands whose bytes are a tag, by which the written ones are known.
class Stream {
public:
  StateTracker Tracker;

  template <typename CommandT>
  void Run(CommandT& command, const std::string& tag, ze_result_t result = ZE_RESULT_SUCCESS) {
    // Commands that return a handle have no result to set.
    if constexpr (requires { command.m_Return.Value = result; }) {
      command.m_Return.Value = result;
    }
    command.m_Key = ++m_Key;
    Tracker.TrackAdvice(command);
    Tracker.Track(command, tag.data(), tag.size());
  }

private:
  uint64_t m_Key{};
};

template <typename T>
HandleArrayArgument<T> Created(uintptr_t handle, GITSKey key) {
  const T value = H<T>(handle);
  HandleArrayArgument<T> argument(&value, 1);
  argument.Key = {key};
  return argument;
}

template <typename T>
HandleArgument<T> Used(uintptr_t handle, GITSKey key) {
  HandleArgument<T> argument(H<T>(handle));
  argument.Key = key;
  return argument;
}

constexpr GITSKey DEVICE_KEY = 2;
constexpr GITSKey CONTEXT = 10;
constexpr GITSKey IMMEDIATE = 11;
constexpr GITSKey REGULAR = 12;
constexpr GITSKey MODULE = 13;
constexpr GITSKey BUILD_LOG = 14;
constexpr GITSKey KERNEL = 15;
constexpr GITSKey POOL = 16;
constexpr GITSKey EVENT = 17;

void Setup(Stream& stream) {
  zeInitCommand init;
  stream.Run(init, "init");
  zeDeviceGetCommand devices;
  devices.m_phDevices = Created<ze_device_handle_t>(0x102, DEVICE_KEY);
  stream.Run(devices, "devices");
  zeContextCreateCommand context;
  context.m_phContext = Created<ze_context_handle_t>(0x110, CONTEXT);
  stream.Run(context, "context");
  zeContextCreateCommand failed;
  failed.m_phContext = Created<ze_context_handle_t>(0x1FF, 99);
  stream.Run(failed, "failed", ZE_RESULT_ERROR_UNKNOWN);
  zeCommandListCreateImmediateCommand immediate;
  immediate.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  immediate.m_phCommandList = Created<ze_command_list_handle_t>(0x111, IMMEDIATE);
  stream.Run(immediate, "immediate");
  zeCommandListCreateCommand regular;
  regular.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  regular.m_phCommandList = Created<ze_command_list_handle_t>(0x112, REGULAR);
  stream.Run(regular, "regular");
  zeModuleCreateCommand module;
  module.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  module.m_phModule = Created<ze_module_handle_t>(0x113, MODULE);
  module.m_phBuildLog = Created<ze_module_build_log_handle_t>(0x114, BUILD_LOG);
  stream.Run(module, "module");
  zeModuleBuildLogDestroyCommand log;
  log.m_hModuleBuildLog = Used<ze_module_build_log_handle_t>(0x114, BUILD_LOG);
  stream.Run(log, "logDestroy");
  zeKernelCreateCommand kernel;
  kernel.m_hModule = Used<ze_module_handle_t>(0x113, MODULE);
  kernel.m_phKernel = Created<ze_kernel_handle_t>(0x115, KERNEL);
  stream.Run(kernel, "kernel");
  zeModuleGetGlobalPointerCommand global;
  global.m_hModule = Used<ze_module_handle_t>(0x113, MODULE);
  stream.Run(global, "global");
  zeMemAllocHostCommand freed;
  freed.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  freed.m_size = 4;
  freed.m_pptr.Value = FREED;
  stream.Run(freed, "freedAlloc");
  for (const char* tag : {"arg0old", "arg0"}) {
    zeKernelSetArgumentValueCommand argument;
    argument.m_hKernel = Used<ze_kernel_handle_t>(0x115, KERNEL);
    argument.m_argIndex = 0;
    stream.Run(argument, tag);
  }
  zeKernelSetArgumentValueCommand image;
  image.m_hKernel = Used<ze_kernel_handle_t>(0x115, KERNEL);
  image.m_argIndex = 1;
  image.m_pArgValue.Object = KernelArgumentObject::Image;
  image.m_pArgValue.Key = 98;
  stream.Run(image, "destroyedImageArgument");
  zeKernelSetGroupSizeCommand group;
  group.m_hKernel = Used<ze_kernel_handle_t>(0x115, KERNEL);
  stream.Run(group, "group");
  zeMemAllocHostCommand host;
  host.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  host.m_size = 4;
  host.m_pptr.Value = HOST;
  stream.Run(host, "host");
  zeMemAllocDeviceCommand device;
  device.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  device.m_hDevice = Used<ze_device_handle_t>(0x102, DEVICE_KEY);
  device.m_size = 4;
  device.m_pptr.Value = DEVICE;
  stream.Run(device, "device");
  zeMemFreeCommand free;
  free.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  free.m_ptr.Value = FREED;
  stream.Run(free, "free");
  zeEventPoolCreateCommand pool;
  pool.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  pool.m_phEventPool = Created<ze_event_pool_handle_t>(0x116, POOL);
  stream.Run(pool, "pool");
  zeEventCreateCommand event;
  event.m_hEventPool = Used<ze_event_pool_handle_t>(0x116, POOL);
  event.m_phEvent = Created<ze_event_handle_t>(0x117, EVENT);
  stream.Run(event, "event");
  zeCommandListAppendLaunchKernelCommand launch;
  launch.m_hCommandList = Used<ze_command_list_handle_t>(0x111, IMMEDIATE);
  stream.Run(launch, "launch");
}

struct Written {
  unsigned Id{};
  std::string Data;
};

std::vector<Written> Restore(const StateTracker& tracker) {
  std::vector<Written> written;
  RestoreState(tracker, Driver(), Memory(), 1, [&](const stream::CommandSerializer& command) {
    written.push_back({command.Id(), std::string(command.Data(), command.Size())});
  });
  return written;
}

MemoryUpdateCommand Update(const Written& written) {
  MemoryUpdateCommand command;
  DecodeCursor data(written.Data.data(), written.Data.size());
  Decode(data, command);
  return command;
}

std::string Refusal(const StateTracker& tracker) {
  try {
    CheckRestorable(tracker, Driver());
  } catch (const std::exception& error) {
    return error.what();
  }
  return {};
}

TEST_CASE("Level Zero subcapture: restore", "[LevelZero][subcapture]") {
  g_Fake = {};
  g_Fake.Memory[HOST] = {1, 2, 0xEE, 4};
  g_Fake.Memory[DEVICE] = {5, 0xEE, 7, 8};
  g_Fake.Memory[PLAIN] = {9, 9, 9, 9};
  g_Fake.Events[H<ze_event_handle_t>(0x117)] = ZE_RESULT_SUCCESS;
  g_Fake.Binary = Elf({".text.fill", ".data.const"});

  Stream stream;
  Setup(stream);
  UNSCOPED_INFO("a stream of supported commands is restored");
  CHECK(Refusal(stream.Tracker).empty());
  const std::vector<Written> written = Restore(stream.Tracker);

  const std::vector<std::string> recorded = {
      "init", "devices", "context", "immediate", "regular",    "module", "kernel",
      "host", "device",  "pool",    "event",     "logDestroy", "global"};
  bool creations = written.size() > recorded.size();
  for (size_t i = 0; creations && i < recorded.size(); ++i) {
    creations = written[i].Data == recorded[i];
  }
  UNSCOPED_INFO("objects are created, then their state set, in the order of the stream");
  CHECK(creations);

  const auto id = [](CommandId command) { return static_cast<unsigned>(command); };
  const std::vector<unsigned> expected = {id(CommandId::ID_META_MEMORY_UPDATE),
                                          id(CommandId::ID_ZECOMMANDLISTCREATEIMMEDIATE),
                                          id(CommandId::ID_ZEMEMALLOCHOST),
                                          id(CommandId::ID_META_MEMORY_UPDATE),
                                          id(CommandId::ID_ZECOMMANDLISTAPPENDMEMORYCOPY),
                                          id(CommandId::ID_ZECOMMANDLISTHOSTSYNCHRONIZE),
                                          id(CommandId::ID_META_MEMORY_UPDATE),
                                          id(CommandId::ID_ZEKERNELSETARGUMENTVALUE),
                                          id(CommandId::ID_ZEKERNELSETGROUPSIZE),
                                          id(CommandId::ID_ZECOMMANDLISTAPPENDSIGNALEVENT),
                                          id(CommandId::ID_ZECOMMANDLISTHOSTSYNCHRONIZE),
                                          id(CommandId::ID_ZECOMMANDLISTDESTROY),
                                          id(CommandId::ID_ZEMEMFREE)};
  std::vector<unsigned> ids;
  for (size_t i = recorded.size(); i < written.size(); ++i) {
    ids.push_back(written[i].Id);
  }
  UNSCOPED_INFO("then the memory, the state of the kernels and the signaled events");
  CHECK(ids == expected);
  if (ids == expected) {
    const MemoryUpdateCommand host = Update(written[recorded.size()]);
    const MemoryUpdateCommand device = Update(written[recorded.size() + 3]);
    const MemoryUpdateCommand plain = Update(written[recorded.size() + 6]);
    UNSCOPED_INFO("host memory is written with the addresses of the stream");
    CHECK((host.m_Address == HOST && host.m_Data == std::vector<uint8_t>{1, 2, 0xAA, 4}));
    UNSCOPED_INFO("device memory goes through staging memory");
    CHECK((device.m_Address != DEVICE && device.m_Data == std::vector<uint8_t>{5, 0xAA, 7, 8}));
    UNSCOPED_INFO("plain memory is written");
    CHECK((plain.m_Address == PLAIN && plain.m_Data == std::vector<uint8_t>{9, 9, 9, 9}));
  }
  UNSCOPED_INFO("the replay releases what the restore made");
  CHECK((g_Fake.Destroyed == 1 && g_Fake.Freed == 1));

  g_Fake.Events[H<ze_event_handle_t>(0x117)] = ZE_RESULT_NOT_READY;
  unsigned signals = 0;
  for (const Written& command : Restore(stream.Tracker)) {
    signals += command.Id == id(CommandId::ID_ZECOMMANDLISTAPPENDSIGNALEVENT) ? 1 : 0;
  }
  UNSCOPED_INFO("an event that is not signaled stays so");
  CHECK(signals == 0);
}

// Plain memory larger than a slice of the restore, not aligned to a word.
TEST_CASE("Level Zero subcapture: slices", "[LevelZero][subcapture]") {
  constexpr size_t SIZE = (size_t{16} << 20) + 32;
  std::vector<uint64_t> words(SIZE / sizeof(uint64_t) + 1);
  const auto* start = reinterpret_cast<const uint8_t*>(words.data()) + 1;
  ReplayMemory memory = Memory();
  memory.PlainMemory = [&] {
    return std::vector<std::tuple<uint64_t, const void*, size_t>>{{PLAIN + 1, start, SIZE}};
  };
  std::vector<std::pair<uintptr_t, size_t>> slices;
  memory.RecordedAddresses = [&](uint8_t*, size_t size, uint64_t source, size_t*) {
    slices.emplace_back(static_cast<uintptr_t>(source), size);
  };
  const Stream stream;
  RestoreState(stream.Tracker, Driver(), memory, 1, [](const stream::CommandSerializer&) {});
  UNSCOPED_INFO("a slice of the contents ends where a word does");
  CHECK((slices.size() == 2 && (slices[0].first + slices[0].second) % sizeof(uint64_t) == 0 &&
         slices[1].first == slices[0].first + slices[0].second &&
         slices[0].second + slices[1].second == SIZE));
}

TEST_CASE("Level Zero subcapture: refusals", "[LevelZero][subcapture]") {
  g_Fake = {};
  g_Fake.Binary = Elf({".text.fill"});
  {
    Stream stream;
    Setup(stream);
    zeCommandListAppendBarrierCommand barrier;
    barrier.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
    stream.Run(barrier, "barrier");
    UNSCOPED_INFO("an appended barrier is not a launch");
    CHECK(stream.Tracker.RegularLaunches() == 0);
    UNSCOPED_INFO("a regular list with commands is restored");
    CHECK(Refusal(stream.Tracker).empty());
    zeCommandListAppendLaunchKernelCommand regularLaunch;
    regularLaunch.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
    stream.Run(regularLaunch, "regularLaunch");
    UNSCOPED_INFO("a launch of a regular list is counted");
    CHECK(stream.Tracker.RegularLaunches() == 1);
    zeCommandListResetCommand reset;
    reset.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
    stream.Run(reset, "reset");
    stream.Run(regularLaunch, "mutableLaunch");
    zeCommandListGetNextCommandIdExpCommand mutableId;
    mutableId.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
    stream.Run(mutableId, "mutableId");
    UNSCOPED_INFO("a list with mutable commands is refused");
    CHECK(Refusal(stream.Tracker).find("mutable") != std::string::npos);
    stream.Run(reset, "reset");
    UNSCOPED_INFO("a reset list is not");
    CHECK(Refusal(stream.Tracker).empty());
    stream.Run(mutableId, "mutableId");
    UNSCOPED_INFO("a list that gave an id before anything was appended to it is");
    CHECK(Refusal(stream.Tracker).find("mutable") != std::string::npos);
    stream.Run(reset, "reset");
    zeCommandListCreateCloneExpCommand clone;
    clone.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
    clone.m_phClonedCommandList = Created<ze_command_list_handle_t>(0x119, 19);
    Stream cloning;
    Setup(cloning);
    cloning.Run(clone, "clone");
    UNSCOPED_INFO("a clone is refused");
    CHECK(Refusal(cloning.Tracker).find("zeCommandListCreateCloneExp") != std::string::npos);
    g_Fake.Binary = Elf({".text.fill", ".bss.global"});
    UNSCOPED_INFO("a module with writable globals is refused");
    CHECK(Refusal(stream.Tracker).find("global variables") != std::string::npos);
    g_Fake.Binary = Elf({".text.fill", ".data.global_const", ".data.const"});
    UNSCOPED_INFO("a module with constant globals is not");
    CHECK(Refusal(stream.Tracker).empty());
    g_Fake.Binary = Elf({".text.fill", ".data.global"});
    UNSCOPED_INFO("one with initialized writable globals is");
    CHECK(Refusal(stream.Tracker).find("global variables") != std::string::npos);
    g_Fake.Binary = {1, 2, 3};
    UNSCOPED_INFO("a module that cannot be read is refused");
    CHECK(Refusal(stream.Tracker).find("ELF") != std::string::npos);
  }
  g_Fake.Binary = Elf({".text.fill"});
  {
    Stream stream;
    zeVirtualMemReserveCommand reserve;
    stream.Run(reserve, "reserve");
    UNSCOPED_INFO("a command that is not tracked is refused");
    CHECK(Refusal(stream.Tracker).find("zeVirtualMemReserve") != std::string::npos);
  }
  {
    Stream stream;
    Setup(stream);
    ze_external_memory_export_win32_handle_t exported{
        ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_EXPORT_WIN32};
    exported.handle = H<void*>(0x500);
    ze_memory_allocation_properties_t properties{ZE_STRUCTURE_TYPE_MEMORY_ALLOCATION_PROPERTIES,
                                                 &exported};
    zeMemGetAllocPropertiesCommand query;
    query.m_ptr.Value = DEVICE + 1;
    query.m_pMemAllocProperties =
        StructArrayArgument<ze_memory_allocation_properties_t>(&properties, 1, CaptureScope::All);
    stream.Run(query, "export");
    UNSCOPED_INFO("memory of which a handle was exported is refused");
    CHECK(Refusal(stream.Tracker).find("export") != std::string::npos);
    zeMemFreeCommand free;
    free.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
    free.m_ptr.Value = DEVICE;
    stream.Run(free, "free");
    UNSCOPED_INFO("not once it is freed");
    CHECK(Refusal(stream.Tracker).empty());
  }
  {
    Stream stream;
    Setup(stream);
    ze_external_memory_import_win32_handle_t import{ZE_STRUCTURE_TYPE_EXTERNAL_MEMORY_IMPORT_WIN32};
    import.handle = H<void*>(0x500);
    const ze_host_mem_alloc_desc_t desc{ZE_STRUCTURE_TYPE_HOST_MEM_ALLOC_DESC, &import};
    zeMemAllocHostCommand imported;
    imported.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
    imported.m_host_desc =
        StructArrayArgument<ze_host_mem_alloc_desc_t>(&desc, 1, CaptureScope::All);
    imported.m_pptr.Value = 0x5000;
    stream.Run(imported, "imported");
    UNSCOPED_INFO("imported memory is refused");
    CHECK(Refusal(stream.Tracker).find("imported") != std::string::npos);
    zeContextDestroyCommand destroy;
    destroy.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
    stream.Run(destroy, "destroy");
    UNSCOPED_INFO("what a destroyed context held is not restored");
    CHECK((stream.Tracker.Objects().empty() && stream.Tracker.Allocations().empty()));
  }
}

bool Writes(const std::vector<Written>& written, const std::string& tag) {
  return std::any_of(written.begin(), written.end(),
                     [&](const Written& command) { return command.Data == tag; });
}

TEST_CASE("Level Zero subcapture: released", "[LevelZero][subcapture]") {
  g_Fake = {};
  g_Fake.Memory[HOST] = {1, 2, 3, 4};
  g_Fake.Memory[DEVICE] = {5, 6, 7, 8};
  g_Fake.Binary = Elf({".text.fill"});
  Stream stream;
  Setup(stream);

  zeContextMakeMemoryResidentCommand resident;
  resident.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  resident.m_ptr.Value = DEVICE;
  stream.Run(resident, "resident");
  zeModuleGetGlobalPointerCommand global;
  global.m_hModule = Used<ze_module_handle_t>(0x113, MODULE);
  stream.Run(global, "global");
  const std::vector<Written> repeated = Restore(stream.Tracker);
  UNSCOPED_INFO("a pointer that was asked for twice is asked for once");
  CHECK(std::ranges::count(repeated, "global", &Written::Data) == 1);
  UNSCOPED_INFO("memory made resident is made resident again");
  CHECK(Writes(Restore(stream.Tracker), "resident"));
  zeContextEvictMemoryCommand evict;
  evict.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  evict.m_ptr.Value = DEVICE;
  stream.Run(evict, "evict");
  UNSCOPED_INFO("evicted memory is not");
  CHECK(!Writes(Restore(stream.Tracker), "resident"));

  zeKernelDestroyCommand kernel;
  kernel.m_hKernel = Used<ze_kernel_handle_t>(0x115, KERNEL);
  stream.Run(kernel, "kernelDestroy");
  zeModuleDestroyCommand module;
  module.m_hModule = Used<ze_module_handle_t>(0x113, MODULE);
  stream.Run(module, "moduleDestroy");
  zeEventDestroyCommand event;
  event.m_hEvent = Used<ze_event_handle_t>(0x117, EVENT);
  stream.Run(event, "eventDestroy");
  zeEventPoolDestroyCommand pool;
  pool.m_hEventPool = Used<ze_event_pool_handle_t>(0x116, POOL);
  stream.Run(pool, "poolDestroy");
  zeMemFreeCommand free;
  free.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  free.m_ptr.Value = HOST;
  stream.Run(free, "hostFree");

  const std::vector<Written> written = Restore(stream.Tracker);
  bool released = true;
  for (const char* tag : {"module", "logDestroy", "kernel", "arg0", "group", "global", "pool",
                          "event", "host", "kernelDestroy", "moduleDestroy"}) {
    released = released && !Writes(written, tag);
  }
  UNSCOPED_INFO("what was destroyed or freed is not restored");
  CHECK(released);
  UNSCOPED_INFO("what is left is");
  CHECK((Writes(written, "context") && Writes(written, "device")));
}

// What a tag stands for: bytes that name an address.
std::string Naming(const std::string& tag, uint64_t address) {
  return tag + std::string(reinterpret_cast<const char*>(&address), sizeof(address));
}

void Argument(Stream& stream, const std::string& tag) {
  zeKernelSetArgumentValueCommand argument;
  argument.m_hKernel = Used<ze_kernel_handle_t>(0x115, KERNEL);
  argument.m_argIndex = 0;
  stream.Run(argument, tag);
}

void Launch(Stream& stream, const std::string& tag) {
  zeCommandListAppendLaunchKernelCommand launch;
  launch.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
  launch.m_hKernel = Used<ze_kernel_handle_t>(0x115, KERNEL);
  stream.Run(launch, tag);
}

// The modules of a context go with it, and so does what was done with their build logs.
TEST_CASE("Level Zero subcapture: context with modules", "[LevelZero][subcapture]") {
  g_Fake = {};
  g_Fake.Binary = Elf({".text.fill"});
  Stream stream;
  Setup(stream);
  zeContextDestroyCommand destroy;
  destroy.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  stream.Run(destroy, "contextDestroy");
  UNSCOPED_INFO("no build log of a module of a destroyed context is destroyed again");
  CHECK(!Writes(Restore(stream.Tracker), "logDestroy"));
}

// A pointer into freed memory, where a smaller block was allocated and freed since.
TEST_CASE("Level Zero subcapture: freed ranges", "[LevelZero][subcapture]") {
  Stream stream;
  Setup(stream);
  const auto allocate = [&](size_t size) {
    zeMemAllocHostCommand alloc;
    alloc.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
    alloc.m_size = size;
    alloc.m_pptr.Value = 0x8000;
    stream.Run(alloc, "alloc");
    zeMemFreeCommand free;
    free.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
    free.m_ptr.Value = 0x8000;
    stream.Run(free, "free");
  };
  allocate(64);
  allocate(4);
  const uint64_t address = 0x8000 + 32;
  zeKernelSetArgumentValueCommand argument;
  argument.m_hKernel = Used<ze_kernel_handle_t>(0x115, KERNEL);
  argument.m_argIndex = 0;
  argument.m_pArgValue = KernelArgumentValue(&address, sizeof(address), CaptureScope::All);
  stream.Run(argument, "pointer");
  Launch(stream, "launch");
  UNSCOPED_INFO("a smaller block does not hide the freed one around it");
  CHECK(!stream.Tracker.CanAppendAgain(stream.Tracker.Objects().at(REGULAR).Contents.back()));
}

// The tags written, in their order, of those in `tags`.
std::vector<std::string> Order(const std::vector<Written>& written,
                               const std::vector<std::string>& tags) {
  std::vector<std::string> order;
  for (const Written& command : written) {
    if (std::find(tags.begin(), tags.end(), command.Data) != tags.end()) {
      order.push_back(command.Data);
    }
  }
  return order;
}

TEST_CASE("Level Zero subcapture: regular lists", "[LevelZero][subcapture]") {
  g_Fake = {};
  g_Fake.Memory[HOST] = {1, 2, 3, 4};
  g_Fake.Memory[DEVICE] = {5, 6, 7, 8};
  g_Fake.Memory[PLAIN] = {9, 9, 9, 9};
  g_Fake.Binary = Elf({".text.fill"});
  Stream stream;
  Setup(stream);

  Argument(stream, "first");
  Launch(stream, "launch1");
  Argument(stream, "second");
  Launch(stream, "launch2");
  Launch(stream, "launch3");
  Argument(stream, "third");
  zeCommandListCloseCommand close;
  close.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
  stream.Run(close, "close");

  const std::vector<std::string> tags = {"first",   "launch1", "second", "launch2",
                                         "launch3", "third",   "close"};
  UNSCOPED_INFO("each append of a list follows the state its kernel had");
  CHECK(Order(Restore(stream.Tracker), tags) == tags);

  const auto left = [&] {
    return RestoreState(stream.Tracker, Driver(), Memory(), 1,
                        [](const stream::CommandSerializer&) {});
  };
  UNSCOPED_INFO("no list is left empty");
  CHECK(left().empty());

  zeCommandListAppendMemoryCopyCommand bytes;
  bytes.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
  bytes.m_srcptr.Value = HOST;
  stream.Run(bytes, Naming("bytes", DEVICE));
  zeCommandListAppendMemoryCopyCommand copy;
  copy.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
  copy.m_dstptr.Value = DEVICE + 2;
  stream.Run(copy, "copy");
  zeMemFreeCommand free;
  free.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  free.m_ptr.Value = DEVICE;
  stream.Run(free, "free");
  UNSCOPED_INFO("a list that names freed memory is left empty");
  CHECK((left() == std::set<GITSKey>{REGULAR} && !Writes(Restore(stream.Tracker), "launch1")));
  zeMemAllocHostCommand again;
  again.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  again.m_size = 4;
  again.m_pptr.Value = DEVICE;
  stream.Run(again, "again");
  UNSCOPED_INFO("unless it is allocated again");
  CHECK(left().empty());

  zeCommandListAppendSignalEventCommand signal;
  signal.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
  signal.m_hEvent = Used<ze_event_handle_t>(0x117, EVENT);
  stream.Run(signal, "signal");
  zeEventDestroyCommand destroy;
  destroy.m_hEvent = Used<ze_event_handle_t>(0x117, EVENT);
  stream.Run(destroy, "destroyEvent");
  UNSCOPED_INFO("a list that uses a destroyed object is left empty");
  CHECK(left() == std::set<GITSKey>{REGULAR});
}

TEST_CASE("Level Zero subcapture: freed argument", "[LevelZero][subcapture]") {
  g_Fake = {};
  g_Fake.Binary = Elf({".text.fill"});
  g_Fake.Memory[HOST] = {1, 2, 3, 4};
  g_Fake.Memory[PLAIN] = {9, 9, 9, 9};
  Stream stream;
  Setup(stream);
  const uint64_t address = DEVICE;
  zeKernelSetArgumentValueCommand argument;
  argument.m_hKernel = Used<ze_kernel_handle_t>(0x115, KERNEL);
  argument.m_argIndex = 0;
  argument.m_pArgValue = KernelArgumentValue(&address, sizeof(address), CaptureScope::All);
  stream.Run(argument, "pointer");
  Launch(stream, "launch");
  const ListCommand& appended = stream.Tracker.Objects().at(REGULAR).Contents.back();
  UNSCOPED_INFO("a launch can be appended again");
  CHECK(stream.Tracker.CanAppendAgain(appended));
  zeMemFreeCommand free;
  free.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  free.m_ptr.Value = DEVICE;
  stream.Run(free, "free");
  UNSCOPED_INFO("not once the memory of an argument is freed");
  CHECK(!stream.Tracker.CanAppendAgain(stream.Tracker.Objects().at(REGULAR).Contents.back()));
}

// A copy from the memory of another context, which is not restored once that context is gone,
// also where its memory is allocated again.
TEST_CASE("Level Zero subcapture: source context", "[LevelZero][subcapture]") {
  Stream stream;
  Setup(stream);
  zeContextCreateCommand context;
  context.m_phContext = Created<ze_context_handle_t>(0x120, 30);
  stream.Run(context, "source");
  const auto allocate = [&](uintptr_t handle, GITSKey key) {
    zeMemAllocHostCommand alloc;
    alloc.m_hContext = Used<ze_context_handle_t>(handle, key);
    alloc.m_size = 64;
    alloc.m_pptr.Value = 0x8000;
    stream.Run(alloc, "alloc");
  };
  const auto copy = [&](uintptr_t handle, GITSKey key, uint64_t source) {
    zeCommandListAppendMemoryCopyFromContextCommand command;
    command.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
    command.m_hContextSrc = Used<ze_context_handle_t>(handle, key);
    command.m_srcptr.Value = source;
    command.m_size = 64;
    stream.Run(command, "copyFromContext");
    return stream.Tracker.Objects().at(REGULAR).Contents.back();
  };
  allocate(0x120, 30);
  const ListCommand created = copy(0x120, 30, 0x8000);
  // The default context of a driver, which no command of the stream creates.
  const ListCommand byDefault = copy(0x121, 31, 0);
  UNSCOPED_INFO("a copy from another context is appended again");
  CHECK((stream.Tracker.CanAppendAgain(created) && stream.Tracker.CanAppendAgain(byDefault)));
  zeContextDestroyCommand destroy;
  destroy.m_hContext = Used<ze_context_handle_t>(0x120, 30);
  stream.Run(destroy, "destroySource");
  allocate(0x110, CONTEXT);
  UNSCOPED_INFO("not once that context is destroyed");
  CHECK(!stream.Tracker.CanAppendAgain(created));
  UNSCOPED_INFO("one from a living context still is");
  CHECK(stream.Tracker.CanAppendAgain(byDefault));
}

// A command that uses more bytes than the memory allocated again where it was.
TEST_CASE("Level Zero subcapture: smaller memory", "[LevelZero][subcapture]") {
  Stream stream;
  Setup(stream);
  const auto allocate = [&](uint64_t address, size_t size) {
    zeMemAllocHostCommand alloc;
    alloc.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
    alloc.m_size = size;
    alloc.m_pptr.Value = address;
    stream.Run(alloc, "alloc");
  };
  const auto free = [&](uint64_t address) {
    zeMemFreeCommand command;
    command.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
    command.m_ptr.Value = address;
    stream.Run(command, "free");
  };
  const auto appended = [&]() -> const ListCommand& {
    return stream.Tracker.Objects().at(REGULAR).Contents.back();
  };
  allocate(0x8000, 64);
  zeCommandListAppendMemoryCopyCommand copy;
  copy.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
  copy.m_dstptr.Value = 0x8000;
  copy.m_srcptr.Value = HOST;
  copy.m_size = 4;
  stream.Run(copy, "short");
  const ListCommand little = appended();
  copy.m_srcptr.Value = 0;
  copy.m_size = 64;
  stream.Run(copy, "long");
  const ListCommand much = appended();
  const ze_copy_region_t box{0, 0, 0, 4, 8, 1};
  zeCommandListAppendMemoryCopyRegionCommand rows;
  rows.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
  rows.m_dstptr.Value = 0x8000;
  rows.m_dstRegion = StructArrayArgument<ze_copy_region_t>(&box, 1, CaptureScope::All);
  rows.m_dstPitch = 8;
  stream.Run(rows, "region");
  const ListCommand region = appended();
  const ze_copy_region_t past{32, 0, 0, 4, 1, 1};
  rows.m_dstRegion = StructArrayArgument<ze_copy_region_t>(&past, 1, CaptureScope::All);
  stream.Run(rows, "past");
  const ListCommand beyond = appended();
  free(0x8000);
  allocate(0x8000, 8);
  UNSCOPED_INFO("a copy that fits the new memory is appended again");
  CHECK(stream.Tracker.CanAppendAgain(little));
  UNSCOPED_INFO("one that does not is not");
  CHECK(!stream.Tracker.CanAppendAgain(much));
  UNSCOPED_INFO("nor is a copy of a region that does not");
  CHECK(!stream.Tracker.CanAppendAgain(region));
  UNSCOPED_INFO("nor one of a region that starts past it");
  CHECK(!stream.Tracker.CanAppendAgain(beyond));
  free(0x8000);
  allocate(0x8000, 64);
  UNSCOPED_INFO("all fit memory of the old size");
  CHECK((stream.Tracker.CanAppendAgain(much) && stream.Tracker.CanAppendAgain(region)));
}

TEST_CASE("Level Zero subcapture: event devices", "[LevelZero][subcapture]") {
  g_Fake = {};
  g_Fake.Binary = Elf({".text.fill"});
  g_Fake.Events[H<ze_event_handle_t>(0x117)] = ZE_RESULT_SUCCESS;
  // The device of the list the signal of an event of the pool is restored with.
  const auto signaledOn = [](bool named) {
    Stream stream;
    zeDeviceGetCommand devices;
    devices.m_phDevices = Created<ze_device_handle_t>(0x102, DEVICE_KEY);
    stream.Run(devices, "devices");
    zeContextCreateCommand context;
    context.m_phContext = Created<ze_context_handle_t>(0x110, CONTEXT);
    stream.Run(context, "context");
    zeCommandQueueCreateCommand queue;
    queue.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
    queue.m_hDevice = Used<ze_device_handle_t>(0x104, 4);
    queue.m_phCommandQueue = Created<ze_command_queue_handle_t>(0x118, 18);
    stream.Run(queue, "queue");
    zeEventPoolCreateCommand pool;
    pool.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
    pool.m_phEventPool = Created<ze_event_pool_handle_t>(0x116, POOL);
    if (named) {
      pool.m_phDevices = Created<ze_device_handle_t>(0x103, 3);
    }
    stream.Run(pool, "pool");
    zeEventCreateCommand event;
    event.m_hEventPool = Used<ze_event_pool_handle_t>(0x116, POOL);
    event.m_phEvent = Created<ze_event_handle_t>(0x117, EVENT);
    stream.Run(event, "event");
    g_Fake.ListDevices.clear();
    Restore(stream.Tracker);
    return g_Fake.ListDevices;
  };
  UNSCOPED_INFO("an event is signaled on a device of its pool");
  CHECK(signaledOn(true) == std::vector{H<ze_device_handle_t>(0x103)});
  UNSCOPED_INFO("or one its context is used with");
  CHECK(signaledOn(false) == std::vector{H<ze_device_handle_t>(0x104)});

  // Of a context of the second driver, of which only `context` tells something.
  const auto onSecondDriver = [](const auto& context) {
    Stream stream;
    for (const auto& [driver, device] : {std::pair{0x10, 0x102}, std::pair{0x20, 0x105}}) {
      zeDeviceGetCommand devices;
      devices.m_hDriver = Used<ze_driver_handle_t>(driver, driver);
      devices.m_phDevices = Created<ze_device_handle_t>(device, device);
      stream.Run(devices, "devices" + std::to_string(driver));
    }
    context(stream);
    zeEventPoolCreateCommand pool;
    pool.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
    pool.m_phEventPool = Created<ze_event_pool_handle_t>(0x116, POOL);
    stream.Run(pool, "pool");
    zeEventCreateCommand event;
    event.m_hEventPool = Used<ze_event_pool_handle_t>(0x116, POOL);
    event.m_phEvent = Created<ze_event_handle_t>(0x117, EVENT);
    stream.Run(event, "event");
    g_Fake.ListDevices.clear();
    Restore(stream.Tracker);
    return g_Fake.ListDevices;
  };
  const std::vector second{H<ze_device_handle_t>(0x105)};
  UNSCOPED_INFO("or one of the driver of a created context");
  CHECK(onSecondDriver([](Stream& stream) {
          zeContextCreateCommand create;
          create.m_hDriver = Used<ze_driver_handle_t>(0x20, 0x20);
          create.m_phContext = Created<ze_context_handle_t>(0x110, CONTEXT);
          stream.Run(create, "context");
        }) == second);
  UNSCOPED_INFO("or of a default context");
  CHECK(onSecondDriver([](Stream& stream) {
          zeDriverGetDefaultContextCommand get;
          get.m_hDriver = Used<ze_driver_handle_t>(0x20, 0x20);
          get.m_Return = Used<ze_context_handle_t>(0x110, CONTEXT);
          stream.Run(get, "default");
        }) == second);
  UNSCOPED_INFO("a device a context was created for");
  CHECK(onSecondDriver([](Stream& stream) {
          zeContextCreateExCommand create;
          create.m_hDriver = Used<ze_driver_handle_t>(0x20, 0x20);
          create.m_phDevices = Created<ze_device_handle_t>(0x106, 6);
          create.m_phContext = Created<ze_context_handle_t>(0x110, CONTEXT);
          stream.Run(create, "context");
        }) == std::vector{H<ze_device_handle_t>(0x106)});
  g_Fake.Memory[HOST] = {1, 2, 3, 4};
  UNSCOPED_INFO("or the device of memory of the context");
  CHECK(onSecondDriver([](Stream& stream) {
          zeMemAllocSharedCommand alloc;
          alloc.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
          alloc.m_hDevice = Used<ze_device_handle_t>(0x106, 6);
          alloc.m_size = 4;
          alloc.m_pptr.Value = HOST;
          stream.Run(alloc, "shared");
        }) == std::vector{H<ze_device_handle_t>(0x106)});
}

TEST_CASE("Level Zero subcapture: memory advice", "[LevelZero][subcapture]") {
  g_Fake = {};
  g_Fake.Binary = Elf({".text.fill"});
  g_Fake.Memory[HOST] = {1, 2, 3, 4};
  g_Fake.Memory[DEVICE] = {5, 6, 7, 8};
  Stream stream;
  Setup(stream);
  const auto advise = [&](uintptr_t list, GITSKey key, uint64_t address,
                          ze_memory_advice_t advice) {
    zeCommandListAppendMemAdviseCommand command;
    command.m_hCommandList = Used<ze_command_list_handle_t>(list, key);
    command.m_hDevice = Used<ze_device_handle_t>(0x102, DEVICE_KEY);
    command.m_ptr.Value = address;
    command.m_size = 4;
    command.m_advice = advice;
    stream.Run(command, "advise");
  };
  const auto execute = [&] {
    zeCommandQueueExecuteCommandListsCommand command;
    command.m_phCommandLists = Created<ze_command_list_handle_t>(0x112, REGULAR);
    stream.Run(command, "execute");
  };
  using Given = std::vector<std::pair<uint64_t, ze_memory_advice_t>>;
  // The advice the restore writes of its own, apart from the appends it writes again to the
  // regular list, and whether all of it comes before the memory.
  bool beforeMemory = true;
  const auto restored = [&] {
    Given given;
    bool memory = false;
    for (const Written& written : Restore(stream.Tracker)) {
      memory = memory || written.Id == static_cast<unsigned>(CommandId::ID_META_MEMORY_UPDATE);
      if (written.Id == static_cast<unsigned>(CommandId::ID_ZECOMMANDLISTAPPENDMEMADVISE) &&
          written.Data != "advise") {
        zeCommandListAppendMemAdviseCommand command;
        DecodeCursor data(written.Data.data(), written.Data.size());
        Decode(data, command);
        given.emplace_back(command.m_ptr.Value, command.m_advice.Value);
        beforeMemory = beforeMemory && !memory;
      }
    }
    return given;
  };

  constexpr ze_memory_advice_t READ_MOSTLY = ZE_MEMORY_ADVICE_SET_READ_MOSTLY;
  constexpr ze_memory_advice_t NOT_READ_MOSTLY = ZE_MEMORY_ADVICE_CLEAR_READ_MOSTLY;
  constexpr ze_memory_advice_t PREFERRED = ZE_MEMORY_ADVICE_SET_PREFERRED_LOCATION;
  advise(0x111, IMMEDIATE, HOST, READ_MOSTLY);
  advise(0x112, REGULAR, DEVICE, PREFERRED);
  UNSCOPED_INFO("advice of an immediate list is given again, before the memory");
  CHECK((restored() == Given{{HOST, READ_MOSTLY}} && beforeMemory));
  execute();
  UNSCOPED_INFO("that of a regular list once it ran");
  CHECK((restored() == Given{{HOST, READ_MOSTLY}, {DEVICE, PREFERRED}} && beforeMemory));
  advise(0x111, IMMEDIATE, HOST, NOT_READ_MOSTLY);
  advise(0x111, IMMEDIATE, HOST, READ_MOSTLY);
  UNSCOPED_INFO("each once, in the order in which it was given last");
  CHECK(restored() == Given{{DEVICE, PREFERRED}, {HOST, NOT_READ_MOSTLY}, {HOST, READ_MOSTLY}});

  zeMemFreeCommand free;
  free.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  free.m_ptr.Value = DEVICE;
  stream.Run(free, "free");
  execute();
  UNSCOPED_INFO("advice for freed memory is not given");
  CHECK((restored() == Given{{HOST, NOT_READ_MOSTLY}, {HOST, READ_MOSTLY}} &&
         Refusal(stream.Tracker).empty()));

  advise(0x111, IMMEDIATE, 0x9000, READ_MOSTLY);
  UNSCOPED_INFO("advice for memory the application did not allocate is refused");
  CHECK(Refusal(stream.Tracker).find("zeCommandListAppendMemAdvise") != std::string::npos);
}

TEST_CASE("Level Zero subcapture: residency", "[LevelZero][subcapture]") {
  g_Fake = {};
  g_Fake.Binary = Elf({".text.fill"});
  g_Fake.Memory[HOST] = {1, 2, 3, 4};
  g_Fake.Memory[DEVICE] = {5, 6, 7, 8};
  Stream stream;
  Setup(stream);
  constexpr GITSKey OTHER_DEVICE = 40;
  const auto change = [&](auto& command, const std::string& tag, GITSKey device, uint64_t address,
                          size_t size) {
    command.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
    command.m_hDevice = Used<ze_device_handle_t>(0x102, device);
    command.m_ptr.Value = address;
    command.m_size = size;
    stream.Run(command, tag);
  };
  const auto resident = [&](const std::string& tag, GITSKey device, uint64_t address, size_t size) {
    zeContextMakeMemoryResidentCommand command;
    change(command, tag, device, address, size);
  };
  const auto evict = [&](GITSKey device, uint64_t address, size_t size) {
    zeContextEvictMemoryCommand command;
    change(command, "evict", device, address, size);
  };
  using Tags = std::vector<std::string>;
  const auto restored = [&] {
    Tags tags;
    for (const Written& written : Restore(stream.Tracker)) {
      if (written.Data == "first" || written.Data == "second" || written.Data == "inner") {
        tags.push_back(written.Data);
      }
    }
    return tags;
  };

  resident("first", DEVICE_KEY, HOST, 4);
  resident("second", OTHER_DEVICE, HOST, 4);
  resident("inner", DEVICE_KEY, DEVICE + 1, 2);
  UNSCOPED_INFO("memory is made resident on each device again, also a part of an allocation");
  CHECK(restored() == Tags{"first", "second", "inner"});
  evict(OTHER_DEVICE, HOST, 4);
  UNSCOPED_INFO("an eviction is of one device");
  CHECK(restored() == Tags{"first", "inner"});
  evict(DEVICE_KEY, DEVICE, 4);
  UNSCOPED_INFO("and of what it covers");
  CHECK((restored() == Tags{"first"} && Refusal(stream.Tracker).empty()));

  evict(DEVICE_KEY, HOST, 2);
  UNSCOPED_INFO("an eviction of a part of what is resident is refused");
  CHECK(Refusal(stream.Tracker).find("zeContextEvictMemory") != std::string::npos);

  Stream other;
  Setup(other);
  zeContextMakeMemoryResidentCommand unknown;
  unknown.m_ptr.Value = 0x9000;
  other.Run(unknown, "unknown");
  UNSCOPED_INFO("residency of memory the application did not allocate is refused");
  CHECK(Refusal(other.Tracker).find("zeContextMakeMemoryResident") != std::string::npos);
}

TEST_CASE("Level Zero subcapture: other calls", "[LevelZero][subcapture]") {
  Stream stream;
  zesDeviceEnumPowerDomainsCommand domains;
  stream.Run(domains, "domains");
  zesPowerGetEnergyCounterCommand counter;
  stream.Run(counter, "counter");
  stream.Run(domains, "domains");
  UNSCOPED_INFO("only the calls of Sysman that give handles are repeated");
  CHECK((stream.Tracker.Discovery().size() == 1 && stream.Tracker.Unsupported().empty()));

  zeCommandListCreateCommand regular;
  regular.m_phCommandList = Created<ze_command_list_handle_t>(0x112, REGULAR);
  stream.Run(regular, "regular");
  const auto mutableAfter = [&](auto command) {
    command.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
    stream.Run(command, "id");
    const bool marked = stream.Tracker.Objects().at(REGULAR).Mutable;
    zeCommandListResetCommand reset;
    reset.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
    stream.Run(reset, "reset");
    return marked;
  };
  UNSCOPED_INFO("every call that gives the id of a command marks its list mutable");
  CHECK((mutableAfter(zeCommandListGetNextCommandIdExpCommand{}) &&
         mutableAfter(zeCommandListGetNextCommandIdExtCommand{}) &&
         mutableAfter(zeCommandListGetNextCommandIdWithKernelsExpCommand{}) &&
         mutableAfter(zeCommandListGetNextCommandIdWithKernelsExtCommand{})));

  zeMemGetIpcHandleCommand handle;
  stream.Run(handle, "handle");
  UNSCOPED_INFO("an export of an IPC handle is refused");
  CHECK(stream.Tracker.Unsupported() == "zeMemGetIpcHandle");

  Stream tools;
  zetMetricGroupGetCommand groups;
  tools.Run(groups, "groups");
  zeFabricVertexGetExpCommand vertices;
  tools.Run(vertices, "vertices");
  zerGetDefaultContextCommand context;
  tools.Run(context, "context");
  UNSCOPED_INFO("calls that give handles of Tools, fabric and the runtime are repeated");
  CHECK((tools.Tracker.Discovery().size() == 3 && tools.Tracker.Unsupported().empty()));
  const auto refused = [](auto command) {
    Stream created;
    created.Run(command, "create");
    return created.Tracker.Unsupported() == command.GetName();
  };
  UNSCOPED_INFO("calls that create what the restore does not are refused");
  CHECK((refused(zetMetricQueryPoolCreateCommand{}) && refused(zetMetricQueryCreateCommand{}) &&
         refused(zeModuleInspectLinkageExtCommand{}) &&
         refused(zesInfoLogCreateInstanceExtCommand{})));
  UNSCOPED_INFO("calls that change a setting through Sysman are refused");
  CHECK((refused(zesPowerSetLimitsExtCommand{}) && refused(zesFrequencySetRangeCommand{}) &&
         refused(zesDeviceSetHealthStatusExtCommand{}) && refused(zesDeviceResetCommand{}) &&
         refused(zesRasClearStateExpCommand{}) && refused(zesDiagnosticsRunTestsCommand{})));
  UNSCOPED_INFO("calls that change how a cache is used are refused");
  CHECK((refused(zeDeviceReserveCacheExtCommand{}) && refused(zeDeviceSetCacheAdviceExtCommand{})));
  Stream queries;
  zesFirmwareGetFlashProgressCommand progress;
  queries.Run(progress, "progress");
  zesDriverEventListenCommand listen;
  queries.Run(listen, "listen");
  UNSCOPED_INFO("calls that only read through Sysman are not");
  CHECK(queries.Tracker.Unsupported().empty());
}

TEST_CASE("Level Zero subcapture: build logs", "[LevelZero][subcapture]") {
  g_Fake = {};
  g_Fake.Binary = Elf({".text.fill"});
  Stream stream;
  zeModuleCreateCommand module;
  module.m_phModule = Created<ze_module_handle_t>(0x113, MODULE);
  module.m_phBuildLog = Created<ze_module_build_log_handle_t>(0x114, BUILD_LOG);
  stream.Run(module, "module");
  zeModuleDestroyCommand destroy;
  destroy.m_hModule = Used<ze_module_handle_t>(0x113, MODULE);
  stream.Run(destroy, "destroy");
  UNSCOPED_INFO("a build log of a destroyed module is refused");
  CHECK(Refusal(stream.Tracker).find("build log") != std::string::npos);
  zeModuleBuildLogDestroyCommand log;
  log.m_hModuleBuildLog = Used<ze_module_build_log_handle_t>(0x114, BUILD_LOG);
  stream.Run(log, "logDestroy");
  UNSCOPED_INFO("once destroyed, nothing of it is restored");
  CHECK((Refusal(stream.Tracker).empty() && Restore(stream.Tracker).empty()));

  zeModuleCreateCommand broken;
  broken.m_phBuildLog = Created<ze_module_build_log_handle_t>(0x119, 19);
  stream.Run(broken, "broken", ZE_RESULT_ERROR_MODULE_BUILD_FAILURE);
  UNSCOPED_INFO("a build log of a module that failed to build is refused");
  CHECK(Refusal(stream.Tracker).find("build log") != std::string::npos);
  log.m_hModuleBuildLog = Used<ze_module_build_log_handle_t>(0x119, 19);
  stream.Run(log, "logDestroy");
  UNSCOPED_INFO("once destroyed, it is not");
  CHECK((Refusal(stream.Tracker).empty() && Restore(stream.Tracker).empty()));
}

// A range the stream does not reach writes nothing and fails.
TEST_CASE("Level Zero subcapture: range not reached", "[LevelZero][subcapture]") {
  const std::string bytes = "command";
  SubcaptureLayer layer(
      {3, 3}, {std::filesystem::temp_directory_path() / "unused", CompressionType::LZ4}, Driver(),
      Memory(), [&] { return std::pair<const char*, uint64_t>(bytes.data(), bytes.size()); },
      [] { return std::vector<std::pair<uint32_t, uint64_t>>{}; },
      [](std::chrono::milliseconds) { return true; });
  zeCommandListAppendLaunchKernelCommand launch;
  layer.Pre(launch);
  std::string failure;
  try {
    layer.Finish();
  } catch (const std::exception& error) {
    failure = error.what();
  }
  UNSCOPED_INFO("a range the stream does not reach fails");
  CHECK(failure.find("has 1 kernel launches") != std::string::npos);
}

TEST_CASE("Level Zero subcapture: fences", "[LevelZero][subcapture]") {
  g_Fake = {};
  g_Fake.Binary = Elf({".text.fill"});
  Stream stream;
  zeContextCreateCommand context;
  context.m_phContext = Created<ze_context_handle_t>(0x110, CONTEXT);
  stream.Run(context, "context");
  zeCommandQueueCreateCommand queue;
  queue.m_hContext = Used<ze_context_handle_t>(0x110, CONTEXT);
  queue.m_phCommandQueue = Created<ze_command_queue_handle_t>(0x118, 18);
  stream.Run(queue, "queue");
  zeFenceCreateCommand fence;
  fence.m_hCommandQueue = Used<ze_command_queue_handle_t>(0x118, 18);
  fence.m_phFence = Created<ze_fence_handle_t>(0x120, 20);
  stream.Run(fence, "fence");
  UNSCOPED_INFO("a fence is restored");
  CHECK(Refusal(stream.Tracker).empty());

  const auto id = [](CommandId command) { return static_cast<unsigned>(command); };
  const auto ids = [&] {
    std::vector<unsigned> written;
    for (const Written& command : Restore(stream.Tracker)) {
      if (command.Data != "context" && command.Data != "queue" && command.Data != "fence") {
        written.push_back(command.Id);
      }
    }
    return written;
  };
  UNSCOPED_INFO("a signaled fence is signaled by its queue");
  CHECK(ids() == std::vector<unsigned>{id(CommandId::ID_ZEFENCERESET),
                                       id(CommandId::ID_ZECOMMANDLISTCREATE),
                                       id(CommandId::ID_ZECOMMANDLISTCLOSE),
                                       id(CommandId::ID_ZECOMMANDQUEUEEXECUTECOMMANDLISTS),
                                       id(CommandId::ID_META_BLOCKING_CALL_RETURNED),
                                       id(CommandId::ID_ZECOMMANDQUEUESYNCHRONIZE),
                                       id(CommandId::ID_META_BLOCKING_CALL_RETURNED),
                                       id(CommandId::ID_ZECOMMANDLISTDESTROY)});
  g_Fake.Fence = ZE_RESULT_NOT_READY;
  UNSCOPED_INFO("one that is not is only reset");
  CHECK(ids() == std::vector<unsigned>{id(CommandId::ID_ZEFENCERESET)});
}

TEST_CASE("Level Zero subcapture: range", "[LevelZero][subcapture]") {
  const LaunchRange one = LaunchRange::Parse("3");
  const LaunchRange range = LaunchRange::Parse("3-6");
  UNSCOPED_INFO("a launch or a range of launches is read");
  CHECK((one.First == 3 && one.Last == 3 && range.First == 3 && range.Last == 6));
  for (const char* text : {"", "0", "6-3", "1-", "a", "-2", "1-2-3"}) {
    bool refused = false;
    try {
      LaunchRange::Parse(text);
    } catch (const std::exception&) {
      refused = true;
    }
    UNSCOPED_INFO(std::string("another text is refused: ") + text);
    CHECK(refused);
  }
}

// A range whose launch is in a regular list ends once the list ran. Its blocking call does not
// return: the new stream would not hold what the call waits for. A process writes one
// subcapture, so this is its only one.
TEST_CASE("Level Zero subcapture: range end", "[LevelZero][subcapture]") {
  g_Fake = {};
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "gitsLevelZeroSubcaptureTest";
  const std::string bytes = "command";
  std::string refusal;
  {
    SubcaptureLayer layer(
        {1, 1}, {path, CompressionType::LZ4}, Driver(), Memory(),
        [&] { return std::pair<const char*, uint64_t>(bytes.data(), bytes.size()); },
        [] {
          return std::vector<std::pair<uint32_t, uint64_t>>{{1, 1}};
        },
        [](std::chrono::milliseconds) { return false; });
    uint64_t key = 0;
    const auto run = [&](auto& command) {
      command.m_Return.Value = ZE_RESULT_SUCCESS;
      command.m_Key = ++key;
      layer.Pre(command);
      layer.Post(command);
    };
    zeCommandListCreateCommand list;
    list.m_phCommandList = Created<ze_command_list_handle_t>(0x112, REGULAR);
    run(list);
    UNSCOPED_INFO("the stream is written from its start");
    CHECK(std::filesystem::exists(path / STREAM_FILE_NAME));
    zeCommandListAppendLaunchKernelCommand launch;
    launch.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
    run(launch);
    try {
      zeCommandListCloseCommand close;
      run(close);
      zeEventHostSignalCommand signal;
      run(signal);
      zeCommandQueueExecuteCommandListsCommand execute;
      const ze_command_list_handle_t handle = H<ze_command_list_handle_t>(0x112);
      execute.m_phCommandLists = HandleArrayArgument<ze_command_list_handle_t>(&handle, 1);
      execute.m_phCommandLists.Key = {REGULAR};
      run(execute);
    } catch (const std::exception& error) {
      UNSCOPED_INFO(std::string("the range lasts until the list ran: ") + error.what());
      CHECK(false);
    }
    try {
      zeEventHostSignalCommand signal;
      run(signal);
    } catch (const std::exception& error) {
      refusal = error.what();
    }
  }
  UNSCOPED_INFO("a range that ends with a call waiting for a later command is refused");
  CHECK(refusal.find("later command") != std::string::npos);
  UNSCOPED_INFO("no stream is left of it");
  CHECK(!std::filesystem::exists(path / STREAM_FILE_NAME));
  std::filesystem::remove_all(path);
}

// A clone of a list the restore left empty holds nothing either. TestRangeEnd writes the one
// subcapture of its process, so this test runs in another.
TEST_CASE("Level Zero subcapture: cloned empty list", "[LevelZero][subcapture]") {
  g_Fake = {};
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "gitsLevelZeroSubcaptureCloneTest";
  const std::string bytes = "command";
  std::string refusal;
  {
    SubcaptureLayer layer(
        {2, 3}, {path, CompressionType::LZ4}, Driver(), Memory(),
        [&] { return std::pair<const char*, uint64_t>(bytes.data(), bytes.size()); },
        [] {
          return std::vector<std::pair<uint32_t, uint64_t>>{{1, 1}};
        },
        [](std::chrono::milliseconds) { return true; });
    uint64_t key = 0;
    const auto run = [&](auto& command) {
      command.m_Return.Value = ZE_RESULT_SUCCESS;
      command.m_Key = ++key;
      layer.Pre(command);
      layer.Post(command);
    };
    zeCommandListCreateCommand list;
    list.m_phCommandList = Created<ze_command_list_handle_t>(0x112, REGULAR);
    run(list);
    zeMemAllocHostCommand alloc;
    alloc.m_size = 4;
    alloc.m_pptr.Value = FREED;
    run(alloc);
    zeCommandListAppendMemoryCopyCommand copy;
    copy.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
    copy.m_dstptr.Value = FREED;
    run(copy);
    zeMemFreeCommand free;
    free.m_ptr.Value = FREED;
    run(free);
    try {
      zeCommandListAppendLaunchKernelCommand launch;
      launch.m_hCommandList = Used<ze_command_list_handle_t>(0x111, IMMEDIATE);
      run(launch);
      run(launch);
      zeCommandListCreateCloneExpCommand clone;
      clone.m_hCommandList = Used<ze_command_list_handle_t>(0x112, REGULAR);
      clone.m_phClonedCommandList = Created<ze_command_list_handle_t>(0x119, 19);
      run(clone);
      zeCommandQueueExecuteCommandListsCommand execute;
      const ze_command_list_handle_t handle = H<ze_command_list_handle_t>(0x119);
      execute.m_phCommandLists = HandleArrayArgument<ze_command_list_handle_t>(&handle, 1);
      execute.m_phCommandLists.Key = {19};
      run(execute);
    } catch (const std::exception& error) {
      refusal = error.what();
    }
  }
  UNSCOPED_INFO("a clone of a list left empty is not executed");
  CHECK(refusal.find("freed memory") != std::string::npos);
  std::filesystem::remove_all(path);
}

// A launch appended to a clone, after its reset, keeps the range open until it ran. It runs
// with any clone made of that list. This test writes a subcapture, so it runs in its own
// process too.
TEST_CASE("Level Zero subcapture: cloned list launch", "[LevelZero][subcapture]") {
  g_Fake = {};
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "gitsLevelZeroSubcaptureCloneLaunchTest";
  const std::string bytes = "command";
  bool ended = false;
  {
    SubcaptureLayer layer(
        {1, 1}, {path, CompressionType::LZ4}, Driver(), Memory(),
        [&] { return std::pair<const char*, uint64_t>(bytes.data(), bytes.size()); },
        [] {
          return std::vector<std::pair<uint32_t, uint64_t>>{{1, 1}};
        },
        [&](std::chrono::milliseconds) {
          ended = true;
          return true;
        });
    uint64_t key = 0;
    const auto run = [&](auto& command) {
      command.m_Return.Value = ZE_RESULT_SUCCESS;
      command.m_Key = ++key;
      layer.Pre(command);
      layer.Post(command);
    };
    const auto clone = [&](uintptr_t source, GITSKey sourceKey, uintptr_t handle,
                           GITSKey cloneKey) {
      zeCommandListCreateCloneExpCommand command;
      command.m_hCommandList = Used<ze_command_list_handle_t>(source, sourceKey);
      command.m_phClonedCommandList = Created<ze_command_list_handle_t>(handle, cloneKey);
      run(command);
    };
    zeCommandListCreateCommand list;
    list.m_phCommandList = Created<ze_command_list_handle_t>(0x112, REGULAR);
    run(list);
    clone(0x112, REGULAR, 0x119, 19);
    zeCommandListResetCommand reset;
    reset.m_hCommandList = Used<ze_command_list_handle_t>(0x119, 19);
    run(reset);
    zeCommandListAppendLaunchKernelCommand launch;
    launch.m_hCommandList = Used<ze_command_list_handle_t>(0x119, 19);
    run(launch);
    zeCommandListCloseCommand close;
    close.m_hCommandList = Used<ze_command_list_handle_t>(0x119, 19);
    run(close);
    clone(0x119, 19, 0x11a, 20);
    zeEventHostSignalCommand signal;
    run(signal);
    UNSCOPED_INFO("a launch appended to a clone keeps the range open");
    CHECK(!ended);
    zeCommandQueueExecuteCommandListsCommand execute;
    const ze_command_list_handle_t handle = H<ze_command_list_handle_t>(0x11a);
    execute.m_phCommandLists = HandleArrayArgument<ze_command_list_handle_t>(&handle, 1);
    execute.m_phCommandLists.Key = {20};
    run(execute);
    run(signal);
    UNSCOPED_INFO("until a list that holds it ran");
    CHECK(ended);
  }
  std::filesystem::remove_all(path);
}

// Advice of a call that did not return where the range starts. Here it is for memory the
// application did not allocate, which the restore refuses where it knows of it.
TEST_CASE("Level Zero subcapture: blocked advice", "[LevelZero][subcapture]") {
  g_Fake = {};
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "gitsLevelZeroSubcaptureAdviceTest";
  const std::string bytes = "command";
  std::string refusal;
  {
    SubcaptureLayer layer(
        {2, 2}, {path, CompressionType::LZ4}, Driver(), Memory(),
        [&] { return std::pair<const char*, uint64_t>(bytes.data(), bytes.size()); },
        [] { return std::vector<std::pair<uint32_t, uint64_t>>{}; },
        [](std::chrono::milliseconds) { return true; });
    uint64_t key = 0;
    const auto call = [&](auto& command) {
      command.m_Return.Value = ZE_RESULT_SUCCESS;
      command.m_Key = ++key;
      layer.Pre(command);
    };
    zeCommandListCreateImmediateCommand list;
    list.m_phCommandList = Created<ze_command_list_handle_t>(0x111, IMMEDIATE);
    call(list);
    layer.Post(list);
    zeCommandListAppendLaunchKernelCommand launch;
    launch.m_hCommandList = Used<ze_command_list_handle_t>(0x111, IMMEDIATE);
    call(launch);
    layer.Post(launch);
    zeCommandListAppendMemAdviseCommand advise;
    advise.m_hCommandList = Used<ze_command_list_handle_t>(0x111, IMMEDIATE);
    advise.m_ptr.Value = 0x9000;
    call(advise);
    try {
      call(launch);
    } catch (const std::exception& error) {
      refusal = error.what();
    }
  }
  UNSCOPED_INFO("the range starts with the advice of a call that did not return");
  CHECK(refusal.find("zeCommandListAppendMemAdvise") != std::string::npos);
  std::filesystem::remove_all(path);
}

// A launch or lists appended to a list that captures into a graph do not run. A refused range
// discards its stream, so each of them runs in its own process.
void TestGraphCapture(bool lists) {
  g_Fake = {};
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      (lists ? "gitsLevelZeroSubcaptureGraphListsTest" : "gitsLevelZeroSubcaptureGraphTest");
  const std::string bytes = "command";
  std::string refusal;
  {
    RestoreDriver driver = Driver();
    driver.zeCommandListIsGraphCaptureEnabledExt = [](ze_command_list_handle_t list) {
      return list == H<ze_command_list_handle_t>(0x111) ? ZE_RESULT_QUERY_TRUE
                                                        : ZE_RESULT_QUERY_FALSE;
    };
    SubcaptureLayer layer(
        {1, 1}, {path, CompressionType::LZ4}, driver, Memory(),
        [&] { return std::pair<const char*, uint64_t>(bytes.data(), bytes.size()); },
        [] {
          return std::vector<std::pair<uint32_t, uint64_t>>{{1, 1}};
        },
        [](std::chrono::milliseconds) { return true; });
    uint64_t key = 0;
    const auto run = [&](auto& command) {
      command.m_Return.Value = ZE_RESULT_SUCCESS;
      command.m_Key = ++key;
      layer.Pre(command);
      layer.Post(command);
    };
    try {
      if (lists) {
        zeCommandListImmediateAppendCommandListsExpCommand append;
        append.m_hCommandListImmediate = Used<ze_command_list_handle_t>(0x111, IMMEDIATE);
        run(append);
      } else {
        zeCommandListAppendLaunchKernelCommand launch;
        launch.m_hCommandList = Used<ze_command_list_handle_t>(0x111, IMMEDIATE);
        run(launch);
      }
    } catch (const std::exception& error) {
      refusal = error.what();
    }
  }
  UNSCOPED_INFO("a command that a graph captures is refused");
  CHECK(refusal.find("graph") != std::string::npos);
  UNSCOPED_INFO("no stream is left of it");
  CHECK(!std::filesystem::exists(path / STREAM_FILE_NAME));
  std::filesystem::remove_all(path);
}

TEST_CASE("Level Zero subcapture: capture into a graph", "[LevelZero][subcapture]") {
  TestGraphCapture(false);
}

TEST_CASE("Level Zero subcapture: capture of lists into a graph", "[LevelZero][subcapture]") {
  TestGraphCapture(true);
}

} // namespace
