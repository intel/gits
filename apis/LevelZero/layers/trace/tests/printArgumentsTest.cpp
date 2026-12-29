// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "printArguments.h"
#include "traceLayerAuto.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// Checks how the trace prints arguments and commands. It needs no Level Zero driver.

namespace gits::levelzero {
namespace {

unsigned g_Failures = 0;

void Check(const char* what, const std::string& printed, const std::string& expected) {
  if (printed != expected) {
    ++g_Failures;
    std::cout << "FAILED " << what << ": \"" << printed << "\" instead of \"" << expected << "\""
              << std::endl;
  }
}

// What `print` prints to a stream, which is a file of the temporary directory. The stream is
// not on the stack: the compiler would see the casts of fastOStream.h to the other kind of
// stream there and warn of an overrun.
template <typename Print>
std::string Printed(Print print) {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "LevelZero_print_arguments_test.txt";
  {
    auto stream = std::make_unique<FastOFileStream>(path.string());
    print(*stream);
    stream->Close();
  }
  std::ifstream file(path, std::ios::binary);
  std::string printed((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
  file.close();
  std::filesystem::remove(path);
  return printed;
}

template <typename T>
std::string PrintedArgument(const T& argument) {
  return Printed([&](FastOStream& stream) { PrintArgument(stream, argument); });
}

std::string Flags(uint32_t value) {
  return Printed(
      [&](FastOStream& stream) { PrintFlagBits(stream, value, ZE_DEVICE_MEM_ALLOC_FLAGS_NAMES); });
}

void TestFlags() {
  Check("one flag", Flags(ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_UNCACHED),
        "ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_UNCACHED");
  Check("flags in the order of the names", Flags(3),
        "ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_CACHED|ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_UNCACHED");
  Check("bits without a name", Flags(0x101), "ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_CACHED|0x100");
  Check("no bit with a name", Flags(0x300), "768");
  Check("no flags", Flags(0), "0");
}

void TestEnumerations() {
  Check("a result", PrintedArgument(Argument<ze_result_t>(ZE_RESULT_ERROR_DEVICE_LOST)),
        "ZE_RESULT_ERROR_DEVICE_LOST");
  Check("a value without a name",
        PrintedArgument(Argument<ze_result_t>(static_cast<ze_result_t>(12345))), "12345");
  Check("a version", PrintedArgument(Argument<ze_api_version_t>(ZE_API_VERSION_1_3)),
        "ZE_API_VERSION_1_3");
  Check("an array of enumerants",
        PrintedArgument(ArrayArgument<ze_command_queue_mode_t>(
            std::vector<ze_command_queue_mode_t>{ZE_COMMAND_QUEUE_MODE_DEFAULT,
                                                 ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS}
                .data(),
            2)),
        "[ZE_COMMAND_QUEUE_MODE_DEFAULT, ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS]");
}

void TestArrays() {
  Check("text up to its terminator", PrintedArgument(ArrayArgument<char>("kernel", NullTerminated)),
        "\"kernel\"");
  Check("a null pointer", PrintedArgument(ArrayArgument<uint32_t>()), "nullptr");
  std::vector<uint32_t> numbers(70, 1);
  Check("a long list is cut", PrintedArgument(ArrayArgument<uint32_t>(numbers.data(), 3)),
        "[1, 1, 1]");
  const std::string cut = PrintedArgument(ArrayArgument<uint32_t>(numbers.data(), numbers.size()));
  Check("the elements that are not printed are counted", cut.substr(cut.size() - 8), "...(+6)]");
  const uint8_t bytes[3]{1, 2, 3};
  Check("memory as its size",
        Printed([&](FastOStream& stream) { PrintBytes(stream, ArrayArgument<uint8_t>(bytes, 3)); }),
        "data[count=3]");
  HandleArrayArgument<ze_event_handle_t> events(std::vector<ze_event_handle_t>(2).data(), 2);
  events.Key = {4, 0};
  Check("objects as their keys", PrintedArgument(events), "[O4, O0]");
  Check("an address", PrintedArgument(MemoryArgument(reinterpret_cast<const void*>(0xFF00))),
        "0xff00");
}

void TestStructures() {
  Check("a structure held as its bytes",
        PrintedArgument(Structure<ze_group_count_t>(ze_group_count_t{1, 2, 3}, CaptureScope::All)),
        "{groupCountX=1, groupCountY=2, groupCountZ=3}");

  ze_relaxed_allocation_limits_exp_desc_t limits{
      ZE_STRUCTURE_TYPE_RELAXED_ALLOCATION_LIMITS_EXP_DESC, nullptr,
      ZE_RELAXED_ALLOCATION_LIMITS_EXP_FLAG_MAX_SIZE};
  ze_device_mem_alloc_desc_t desc{ZE_STRUCTURE_TYPE_DEVICE_MEM_ALLOC_DESC, &limits,
                                  ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_CACHED, 2};
  Check("a structure with a chain",
        PrintedArgument(Structure<ze_device_mem_alloc_desc_t>(desc, CaptureScope::All)),
        "{stype=ZE_STRUCTURE_TYPE_DEVICE_MEM_ALLOC_DESC, "
        "pNext={stype=ZE_STRUCTURE_TYPE_RELAXED_ALLOCATION_LIMITS_EXP_DESC, pNext=nullptr, "
        "flags=ZE_RELAXED_ALLOCATION_LIMITS_EXP_FLAG_MAX_SIZE}, "
        "flags=ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_CACHED, ordinal=2}");
}

void TestCustomArguments() {
  const uint64_t address = 0x1000;
  Check("a kernel argument of the size of a number",
        PrintedArgument(KernelArgumentValue(&address, sizeof(address), CaptureScope::All)),
        "0x1000");
  const uint8_t bytes[16]{};
  Check("a larger kernel argument",
        PrintedArgument(KernelArgumentValue(bytes, sizeof(bytes), CaptureScope::All)),
        "data[count=16]");
  KernelArgumentValue image(&address, sizeof(address), CaptureScope::All);
  image.Object = KernelArgumentObject::Image;
  image.Key = 5;
  Check("an image", PrintedArgument(image), "O5");
  Check("a local memory size", PrintedArgument(KernelArgumentValue(nullptr, 64, CaptureScope::All)),
        "nullptr");

  ModuleConstantsArgument constants;
  constants.HasValue = true;
  constants.Ids = {0, 3};
  const uint32_t first = 20;
  const uint64_t second = 80;
  constants.Values.emplace_back(reinterpret_cast<const uint8_t*>(&first), sizeof(first));
  constants.Values.emplace_back(reinterpret_cast<const uint8_t*>(&second), sizeof(second));
  Check("specialization constants", PrintedArgument(constants),
        "[{id=0, value=0x14}, {id=3, value=0x50}]");
}

std::string Traced(Command& command) {
  return Printed([&](FastOStream& stream) {
    std::mutex mutex;
    TraceLayer layer(stream, stream, mutex, false);
    if (auto* close = dynamic_cast<zeCommandListCloseCommand*>(&command)) {
      layer.Post(*close);
    } else if (auto* unsupported = dynamic_cast<UnsupportedCommand*>(&command)) {
      layer.Post(*unsupported);
    } else if (auto* update = dynamic_cast<MemoryUpdateCommand*>(&command)) {
      layer.Post(*update);
    }
  });
}

void TestCommands() {
  zeCommandListCloseCommand close;
  close.m_Key = 7;
  close.m_ThreadId = 1;
  close.m_hCommandList.Key = 3;
  close.m_Return.Value = ZE_RESULT_SUCCESS;
  Check("a command", Traced(close), "7 T1 zeCommandListClose(O3) = ZE_RESULT_SUCCESS\n");

  UnsupportedCommand unsupported(2, "zesDeviceReset");
  unsupported.m_Key = 8;
  Check("a command that is not captured", Traced(unsupported), "8 T2 zesDeviceReset()\n");

  MemoryUpdateCommand update(3);
  update.m_Key = 9;
  update.m_Address = 0xA000;
  update.m_Regions.push_back({0x10, 4});
  update.m_Data.resize(4);
  Check("an update of memory", Traced(update),
        "9 T3 MemoryUpdateCommand(0xa000, [+0x10 data[count=4]])\n");
}

} // namespace
} // namespace gits::levelzero

int main() {
  gits::levelzero::TestFlags();
  gits::levelzero::TestEnumerations();
  gits::levelzero::TestArrays();
  gits::levelzero::TestStructures();
  gits::levelzero::TestCustomArguments();
  gits::levelzero::TestCommands();
  if (gits::levelzero::g_Failures != 0) {
    std::cout << gits::levelzero::g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All checks passed" << std::endl;
  return 0;
}
