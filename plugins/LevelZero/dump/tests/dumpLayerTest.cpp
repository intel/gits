// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandsAuto.h"
#include "commandsCustom.h"
#include "dumpLayer.h"

#include <xxhash.h>

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <map>
#include <memory>
#include <set>
#include <string>
#include <utility>
#include <vector>

// Checks the layer with commands made by the test and a driver that is a table of fakes,
// whose command lists run their copies when the test says so. It needs no Level Zero driver.

namespace gits::levelzero {
namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED " << what << std::endl;
  }
}

template <typename Handle>
Handle H(uintptr_t value) {
  return reinterpret_cast<Handle>(value);
}

struct FakeEvent {
  bool Signaled{false};
};

struct FakeAllocation {
  size_t Size{};
  ze_memory_type_t Type{};
};

struct FakeDriver {
  std::map<uintptr_t, FakeAllocation> Allocations;
  // What each list runs when it executes, in order.
  std::map<ze_command_list_handle_t, std::vector<std::function<void()>>> Lists;
  std::set<ze_command_list_handle_t> Capturing;
  std::map<void*, std::unique_ptr<std::vector<uint8_t>>> Staging;
  std::vector<std::unique_ptr<FakeEvent>> Events;
  unsigned Pools{};
  unsigned LiveEvents{};
  unsigned LivePools{};
  unsigned Copies{};
  // Whether a host wait for an event runs the lists first.
  bool CompleteOnWait{true};

  void Execute() {
    for (auto& [list, operations] : Lists) {
      for (const auto& operation : operations) {
        operation();
      }
      operations.clear();
    }
  }
};

FakeDriver g_Driver;

ze_result_t ZE_APICALL KernelGetName(ze_kernel_handle_t, size_t* size, char* name) {
  static const char NAME[] = "fill";
  if (name != nullptr) {
    std::memcpy(name, NAME, sizeof(NAME));
  }
  *size = sizeof(NAME);
  return ZE_RESULT_SUCCESS;
}

std::map<uintptr_t, FakeAllocation>::const_iterator Containing(const void* address) {
  const auto value = reinterpret_cast<uintptr_t>(address);
  auto found = g_Driver.Allocations.upper_bound(value);
  if (found == g_Driver.Allocations.begin()) {
    return g_Driver.Allocations.end();
  }
  --found;
  return value - found->first < found->second.Size ? found : g_Driver.Allocations.end();
}

ze_result_t ZE_APICALL MemGetAllocProperties(ze_context_handle_t,
                                             const void* address,
                                             ze_memory_allocation_properties_t* properties,
                                             ze_device_handle_t*) {
  const auto found = Containing(address);
  properties->type =
      found == g_Driver.Allocations.end() ? ZE_MEMORY_TYPE_UNKNOWN : found->second.Type;
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL MemGetAddressRange(ze_context_handle_t,
                                          const void* address,
                                          void** base,
                                          size_t* size) {
  const auto found = Containing(address);
  if (found == g_Driver.Allocations.end()) {
    return ZE_RESULT_ERROR_INVALID_ARGUMENT;
  }
  *base = reinterpret_cast<void*>(found->first);
  *size = found->second.Size;
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL MemAllocHost(
    ze_context_handle_t, const ze_host_mem_alloc_desc_t*, size_t size, size_t, void** pointer) {
  auto memory = std::make_unique<std::vector<uint8_t>>(size);
  *pointer = memory->data();
  g_Driver.Staging[*pointer] = std::move(memory);
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL MemFree(ze_context_handle_t, void* pointer) {
  Check("frees its own memory only", g_Driver.Staging.erase(pointer) == 1);
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL EventPoolCreate(ze_context_handle_t,
                                       const ze_event_pool_desc_t* desc,
                                       uint32_t,
                                       ze_device_handle_t*,
                                       ze_event_pool_handle_t* pool) {
  Check("the pool is host visible", (desc->flags & ZE_EVENT_POOL_FLAG_HOST_VISIBLE) != 0);
  *pool = H<ze_event_pool_handle_t>(++g_Driver.Pools);
  ++g_Driver.LivePools;
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL EventPoolDestroy(ze_event_pool_handle_t) {
  --g_Driver.LivePools;
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL EventCreate(ze_event_pool_handle_t,
                                   const ze_event_desc_t* desc,
                                   ze_event_handle_t* event) {
  // Only a host scope makes what a copy wrote visible to the host once a query succeeds.
  Check("the event signals with host scope", desc->signal == ZE_EVENT_SCOPE_FLAG_HOST);
  g_Driver.Events.push_back(std::make_unique<FakeEvent>());
  *event = reinterpret_cast<ze_event_handle_t>(g_Driver.Events.back().get());
  ++g_Driver.LiveEvents;
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL EventDestroy(ze_event_handle_t) {
  --g_Driver.LiveEvents;
  return ZE_RESULT_SUCCESS;
}

FakeEvent& Event(ze_event_handle_t event) {
  return *reinterpret_cast<FakeEvent*>(event);
}

ze_result_t ZE_APICALL EventHostReset(ze_event_handle_t event) {
  Event(event).Signaled = false;
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL EventQueryStatus(ze_event_handle_t event) {
  return Event(event).Signaled ? ZE_RESULT_SUCCESS : ZE_RESULT_NOT_READY;
}

ze_result_t ZE_APICALL EventHostSynchronize(ze_event_handle_t event, uint64_t) {
  if (g_Driver.CompleteOnWait) {
    g_Driver.Execute();
  }
  return EventQueryStatus(event);
}

ze_result_t ZE_APICALL AppendBarrier(ze_command_list_handle_t list,
                                     ze_event_handle_t signal,
                                     uint32_t,
                                     ze_event_handle_t*) {
  g_Driver.Lists[list].push_back([signal] {
    if (signal != nullptr) {
      Event(signal).Signaled = true;
    }
  });
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL AppendMemoryCopy(ze_command_list_handle_t list,
                                        void* destination,
                                        const void* source,
                                        size_t size,
                                        ze_event_handle_t,
                                        uint32_t,
                                        ze_event_handle_t*) {
  ++g_Driver.Copies;
  g_Driver.Lists[list].push_back(
      [destination, source, size] { std::memcpy(destination, source, size); });
  return ZE_RESULT_SUCCESS;
}

ze_result_t ZE_APICALL IsGraphCaptureEnabled(ze_command_list_handle_t list) {
  return g_Driver.Capturing.contains(list) ? ZE_RESULT_QUERY_TRUE : ZE_RESULT_QUERY_FALSE;
}

PluginDriverFunctions Functions() {
  PluginDriverFunctions functions;
  functions.zeKernelGetName = &KernelGetName;
  functions.zeMemGetAllocProperties = &MemGetAllocProperties;
  functions.zeMemGetAddressRange = &MemGetAddressRange;
  functions.zeMemAllocHost = &MemAllocHost;
  functions.zeMemFree = &MemFree;
  functions.zeEventPoolCreate = &EventPoolCreate;
  functions.zeEventPoolDestroy = &EventPoolDestroy;
  functions.zeEventCreate = &EventCreate;
  functions.zeEventDestroy = &EventDestroy;
  functions.zeEventHostReset = &EventHostReset;
  functions.zeEventHostSynchronize = &EventHostSynchronize;
  functions.zeEventQueryStatus = &EventQueryStatus;
  functions.zeCommandListAppendBarrier = &AppendBarrier;
  functions.zeCommandListAppendMemoryCopy = &AppendMemoryCopy;
  functions.zeCommandListIsGraphCaptureEnabledExt = &IsGraphCaptureEnabled;
  return functions;
}

const auto CONTEXT = H<ze_context_handle_t>(0x10);
const auto IMMEDIATE = H<ze_command_list_handle_t>(0x20);
const auto REGULAR = H<ze_command_list_handle_t>(0x21);
const auto KERNEL = H<ze_kernel_handle_t>(0x30);
const auto OTHER_KERNEL = H<ze_kernel_handle_t>(0x31);
const auto SIGNAL = H<ze_event_handle_t>(0x40);

// A layer of its own output, with an immediate list, a regular list and a kernel.
struct Fixture {
  explicit Fixture(const char* name,
                   const std::string& kernels = "+",
                   const PluginDriverFunctions& functions = Functions(),
                   uint64_t maxPendingBytes = 1 << 20) {
    g_Driver = FakeDriver{};
    Path = std::filesystem::temp_directory_path() / "gits_levelzero_dump_test" / name;
    DumpConfig config;
    config.Output = Path.string();
    config.Kernels = kernels;
    config.MaxPendingBytes = maxPendingBytes;
    Dump = std::make_unique<DumpLayer>(config, functions, std::chrono::milliseconds(100));
    Hooks = Dump.get();

    ze_command_list_handle_t list = nullptr;
    zeCommandListCreateImmediateCommand immediate(1, CONTEXT, nullptr, nullptr, &list);
    immediate.m_phCommandList.Value = {IMMEDIATE};
    Hooks->Post(immediate);
    zeCommandListCreateCommand regular(1, CONTEXT, nullptr, nullptr, &list);
    regular.m_phCommandList.Value = {REGULAR};
    Hooks->Post(regular);
  }

  template <typename T>
  T* Allocate(size_t count, ze_memory_type_t type) {
    auto memory = std::make_unique<std::vector<uint8_t>>(count * sizeof(T));
    T* pointer = reinterpret_cast<T*>(memory->data());
    g_Driver.Allocations[reinterpret_cast<uintptr_t>(pointer)] = {memory->size(), type};
    Memory.push_back(std::move(memory));
    return pointer;
  }

  void SetArgument(uint32_t index, uint64_t value, ze_kernel_handle_t kernel = KERNEL) {
    zeKernelSetArgumentValueCommand command(1, kernel, index, sizeof(value), &value);
    Hooks->Pre(command);
    Hooks->Post(command);
  }

  zeCommandListAppendLaunchKernelCommand LaunchCommand(ze_command_list_handle_t list = IMMEDIATE,
                                                       ze_event_handle_t signal = nullptr) {
    zeCommandListAppendLaunchKernelCommand command(1, list, KERNEL, nullptr, signal, 0, nullptr);
    command.m_Key = ++Key;
    return command;
  }

  void Launch(ze_command_list_handle_t list = IMMEDIATE, ze_event_handle_t signal = nullptr) {
    auto command = LaunchCommand(list, signal);
    Hooks->Pre(command);
    Hooks->Post(command);
  }

  // Any command, after which the layer checks the reads.
  void Poll() {
    zeKernelDestroyCommand command(1, H<ze_kernel_handle_t>(0x99));
    Hooks->Post(command);
  }

  std::vector<std::string> Lines() {
    std::ifstream file(Path);
    std::vector<std::string> lines;
    for (std::string line; std::getline(file, line);) {
      lines.push_back(line);
    }
    return lines;
  }

  std::filesystem::path Path;
  std::unique_ptr<DumpLayer> Dump;
  Layer* Hooks{};
  std::vector<std::unique_ptr<std::vector<uint8_t>>> Memory;
  uint64_t Key{100};
};

std::string Hex(uint64_t value) {
  char text[19];
  std::snprintf(text, sizeof(text), "0x%016llx", static_cast<unsigned long long>(value));
  return text;
}

std::string Hash(const void* data, size_t size) {
  return Hex(XXH3_64bits(data, size));
}

std::string Address(const void* pointer) {
  return Hex(reinterpret_cast<uintptr_t>(pointer));
}

std::string Line(uint64_t key,
                 uint64_t launch,
                 const std::string& argument,
                 const std::string& rest) {
  return "- {Kind: Kernel, Key: " + std::to_string(key) + ", Launch: " + std::to_string(launch) +
         ", Kernel: \"fill\", Arg: " + argument + ", " + rest + "}";
}

bool EndsWith(const std::string& line, const std::string& end) {
  return line.size() >= end.size() && line.compare(line.size() - end.size(), end.size(), end) == 0;
}

void TestReadAfterLaunch() {
  Fixture fixture("read.yml");
  auto* device = fixture.Allocate<uint64_t>(4, ZE_MEMORY_TYPE_DEVICE);
  fixture.SetArgument(0, reinterpret_cast<uintptr_t>(device));
  fixture.SetArgument(1, reinterpret_cast<uintptr_t>(device + 1));
  fixture.SetArgument(2, 7);
  device[0] = 1;
  fixture.Launch();
  Check("the entry waits for the read", fixture.Lines().empty());
  Check("an allocation is copied once", g_Driver.Copies == 1);
  // The copy runs after the launch wrote the memory.
  device[0] = 2;
  g_Driver.Execute();
  fixture.Poll();
  const std::vector<std::string> lines = fixture.Lines();
  const std::string hash = Hash(device, 4 * sizeof(uint64_t));
  Check("an entry for each address", lines.size() == 2);
  if (lines.size() == 2) {
    Check("the entry of the start of the allocation",
          lines[0] == Line(101, 1, "0",
                           "Object: " + Address(device) +
                               ", Offset: 0, Type: DeviceUSM, Size: 32, Hash: " + hash));
    Check("the entry of an address within it",
          lines[1] == Line(101, 1, "1",
                           "Object: " + Address(device) +
                               ", Offset: 8, Type: DeviceUSM, Size: 32, Hash: " + hash));
  }
  Check("the memory of the reads is freed", g_Driver.Staging.empty());
}

void TestArgumentsOfTheAppend() {
  Fixture fixture("append.yml");
  auto* first = fixture.Allocate<uint32_t>(4, ZE_MEMORY_TYPE_SHARED);
  auto* second = fixture.Allocate<uint32_t>(4, ZE_MEMORY_TYPE_HOST);
  fixture.SetArgument(0, reinterpret_cast<uintptr_t>(first));
  auto launch = fixture.LaunchCommand();
  fixture.Hooks->Pre(launch);
  fixture.SetArgument(0, reinterpret_cast<uintptr_t>(second));
  fixture.Hooks->Post(launch);
  g_Driver.Execute();
  fixture.Poll();
  const std::vector<std::string> lines = fixture.Lines();
  Check("the arguments are those of the append",
        lines.size() == 1 && lines[0].find("Object: " + Address(first)) != std::string::npos &&
            lines[0].find("Type: SharedUSM") != std::string::npos);
}

void TestNumbering() {
  Fixture fixture("numbering.yml", "3");
  auto* memory = fixture.Allocate<uint32_t>(4, ZE_MEMORY_TYPE_DEVICE);
  fixture.SetArgument(0, reinterpret_cast<uintptr_t>(memory));
  auto failed = fixture.LaunchCommand();
  failed.m_Return.Value = ZE_RESULT_ERROR_INVALID_ARGUMENT;
  fixture.Hooks->Pre(failed);
  fixture.Hooks->Post(failed);
  UnsupportedCommand unsupported(1, "zeCommandListAppendLaunchKernelWithArguments");
  fixture.Hooks->Post(unsupported);
  fixture.Launch();
  fixture.Launch();
  g_Driver.Execute();
  fixture.Poll();
  const std::vector<std::string> lines = fixture.Lines();
  Check("failed and unsupported launches count",
        lines.size() == 1 && lines[0].find("Launch: 3,") != std::string::npos);
}

void TestSkippedLists() {
  Fixture fixture("lists.yml");
  auto* memory = fixture.Allocate<uint32_t>(4, ZE_MEMORY_TYPE_DEVICE);
  fixture.SetArgument(0, reinterpret_cast<uintptr_t>(memory));
  fixture.Launch(REGULAR);
  g_Driver.Capturing.insert(IMMEDIATE);
  fixture.Launch();
  const std::vector<std::string> lines = fixture.Lines();
  Check("launches that cannot be read say why",
        lines.size() == 2 && EndsWith(lines[0], "Offset: 0, Skipped: RegularCommandList}") &&
            EndsWith(lines[1], "Offset: 0, Skipped: GraphCapture}"));
  Check("nothing is appended to them", g_Driver.Lists[REGULAR].empty() && g_Driver.Copies == 0);
}

void TestMultipleKernelsAndImages() {
  Fixture fixture("multiple.yml");
  auto* memory = fixture.Allocate<uint32_t>(4, ZE_MEMORY_TYPE_DEVICE);
  fixture.SetArgument(0, reinterpret_cast<uintptr_t>(memory));
  zeKernelSetArgumentValueCommand image(1, OTHER_KERNEL, 1, sizeof(uint64_t), nullptr);
  image.m_pArgValue.Object = KernelArgumentObject::Image;
  image.m_pArgValue.Key = 5;
  fixture.Hooks->Post(image);
  ze_kernel_handle_t kernels[] = {KERNEL, OTHER_KERNEL};
  zeCommandListAppendLaunchMultipleKernelsIndirectCommand launch(1, IMMEDIATE, 2, kernels, nullptr,
                                                                 nullptr, nullptr, 0, nullptr);
  launch.m_Key = 7;
  fixture.Hooks->Pre(launch);
  fixture.Hooks->Post(launch);
  g_Driver.Execute();
  fixture.Poll();
  const std::vector<std::string> lines = fixture.Lines();
  Check("each kernel of a launch has its arguments",
        lines.size() == 2 &&
            lines[0] == Line(7, 1, "0.0",
                             "Object: " + Address(memory) +
                                 ", Offset: 0, Type: DeviceUSM, "
                                 "Size: 16, Hash: " +
                                 Hash(memory, 16)) &&
            lines[1] == Line(7, 1, "1.1", "Object: O5, Skipped: Image"));
}

void TestWaits() {
  Fixture fixture("waits.yml");
  auto* memory = fixture.Allocate<uint32_t>(4, ZE_MEMORY_TYPE_HOST);
  fixture.SetArgument(0, reinterpret_cast<uintptr_t>(memory));

  fixture.Launch(IMMEDIATE, SIGNAL);
  zeEventHostSynchronizeCommand synchronize(1, SIGNAL, UINT64_MAX);
  fixture.Hooks->Post(synchronize);
  Check("a host wait for the launch waits for the reads", fixture.Lines().size() == 1);

  fixture.Launch();
  zeMemFreeCommand free(1, CONTEXT, memory);
  fixture.Hooks->Pre(free);
  Check("a free waits for the reads", fixture.Lines().size() == 2);

  fixture.Launch();
  zeCommandListDestroyCommand destroy(1, IMMEDIATE);
  fixture.Hooks->Pre(destroy);
  Check("the destruction of the list waits for the reads", fixture.Lines().size() == 3);

  zeContextDestroyCommand context(1, CONTEXT);
  fixture.Hooks->Pre(context);
  Check("the events are destroyed with the context",
        g_Driver.LiveEvents == 0 && g_Driver.LivePools == 0 && g_Driver.Staging.empty());
}

void TestNotComplete() {
  Fixture fixture("exit.yml");
  auto* memory = fixture.Allocate<uint32_t>(4, ZE_MEMORY_TYPE_DEVICE);
  fixture.SetArgument(0, reinterpret_cast<uintptr_t>(memory));
  g_Driver.CompleteOnWait = false;
  fixture.Launch();
  zeMemFreeCommand free(1, CONTEXT, memory);
  fixture.Hooks->Pre(free);
  Check("a wait for reads that do not complete ends", fixture.Lines().empty());
  Check("they are counted at the exit", fixture.Dump->Drain(std::chrono::milliseconds(20)) == 1);
  const std::vector<std::string> lines = fixture.Lines();
  Check("their entries say so",
        lines.size() == 1 && EndsWith(lines[0], "Offset: 0, Skipped: NotCompleteAtExit}"));
}

void TestMemoryLimit() {
  Fixture fixture("limit.yml", "+", Functions(), 16);
  auto* memory = fixture.Allocate<uint32_t>(4, ZE_MEMORY_TYPE_DEVICE);
  fixture.SetArgument(0, reinterpret_cast<uintptr_t>(memory));
  fixture.Launch();
  fixture.Launch();
  g_Driver.Execute();
  fixture.Poll();
  const std::vector<std::string> lines = fixture.Lines();
  Check("a read over the limit is skipped", lines.size() == 2 &&
                                                EndsWith(lines[0], "Skipped: MemoryLimit}") &&
                                                lines[1].find("Hash: ") != std::string::npos);
}

void TestStopDumping() {
  Fixture fixture("stop.yml");
  auto* memory = fixture.Allocate<uint32_t>(4, ZE_MEMORY_TYPE_DEVICE);
  fixture.SetArgument(0, reinterpret_cast<uintptr_t>(memory));
  fixture.Dump->StopDumping();
  fixture.Launch();
  Check("no launch is dumped after the stop", g_Driver.Copies == 0 && fixture.Lines().empty());
}

// The recorder does not write a launch that returns while it closes.
void TestStopDumpingDuringLaunch() {
  Fixture fixture("closing.yml");
  auto* memory = fixture.Allocate<uint32_t>(4, ZE_MEMORY_TYPE_DEVICE);
  fixture.SetArgument(0, reinterpret_cast<uintptr_t>(memory));
  auto launch = fixture.LaunchCommand();
  fixture.Hooks->Pre(launch);
  fixture.Dump->StopDumping();
  fixture.Hooks->Post(launch);
  g_Driver.Execute();
  fixture.Poll();
  Check("a launch that returns after the stop is not dumped",
        g_Driver.Copies == 0 && fixture.Lines().empty());
}

// The addresses of the stream, which the replay maps to its own memory.
constexpr uint64_t RECORDED = 0x7000000000;
uint64_t g_Replayed = 0;

uint64_t ReplayAddress(uint64_t recorded) {
  return recorded - RECORDED < 32 ? g_Replayed + (recorded - RECORDED) : recorded;
}

size_t StreamAddresses(uint8_t* data, size_t size, uint64_t, size_t*) {
  size_t changed = 0;
  for (size_t offset = 0; offset + sizeof(uint64_t) <= size; offset += sizeof(uint64_t)) {
    uint64_t value = 0;
    std::memcpy(&value, data + offset, sizeof(value));
    if (value - g_Replayed < 32) {
      value = RECORDED + (value - g_Replayed);
      std::memcpy(data + offset, &value, sizeof(value));
      ++changed;
    }
  }
  return changed;
}

void TestPlayerAddresses() {
  PluginDriverFunctions functions = Functions();
  functions.ReplayAddress = &ReplayAddress;
  functions.StreamAddresses = &StreamAddresses;
  Fixture fixture("player.yml", "+", functions);
  auto* memory = fixture.Allocate<uint64_t>(4, ZE_MEMORY_TYPE_DEVICE);
  g_Replayed = reinterpret_cast<uintptr_t>(memory);
  memory[0] = g_Replayed + 16;
  fixture.SetArgument(0, RECORDED + 8);
  fixture.Launch();
  g_Driver.Execute();
  fixture.Poll();
  const uint64_t expected[4] = {RECORDED + 16};
  const std::vector<std::string> lines = fixture.Lines();
  Check("the player writes the addresses of the stream",
        lines.size() == 1 && lines[0] == Line(101, 1, "0",
                                              "Object: " + Hex(RECORDED) +
                                                  ", Offset: 8, Type: DeviceUSM, "
                                                  "Size: 32, Hash: " +
                                                  Hash(expected, sizeof(expected))));
}

int Run() {
  TestReadAfterLaunch();
  TestArgumentsOfTheAppend();
  TestNumbering();
  TestSkippedLists();
  TestMultipleKernelsAndImages();
  TestWaits();
  TestNotComplete();
  TestMemoryLimit();
  TestStopDumping();
  TestStopDumpingDuringLaunch();
  TestPlayerAddresses();
  std::cout << (g_Failures == 0 ? "All checks passed" : "Some checks failed") << std::endl;
  return g_Failures == 0 ? 0 : 1;
}

} // namespace
} // namespace gits::levelzero

int main() {
  return gits::levelzero::Run();
}
