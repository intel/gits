// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "printArguments.h"
#include "traceLayerAuto.h"

#include <catch2/catch_test_macros.hpp>

#include <process.h>

#include <filesystem>
#include <fstream>
#include <iterator>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

// Checks how the trace prints arguments and commands. It needs no Level Zero driver.

namespace gits::levelzero {
namespace {

// What `print` prints to a stream, which is a file of the temporary directory. The stream is
// not on the stack: the compiler would see the casts of fastOStream.h to the other kind of
// stream there and warn of an overrun.
template <typename Print>
std::string Printed(Print print) {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() /
      ("LevelZero_print_arguments_test_" + std::to_string(_getpid()) + ".txt");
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

TEST_CASE("Level Zero trace printing: flags", "[LevelZero][printArguments]") {
  UNSCOPED_INFO("one flag");
  CHECK(Flags(ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_UNCACHED) == "ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_UNCACHED");
  UNSCOPED_INFO("flags in the order of the names");
  CHECK(Flags(3) == "ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_CACHED|ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_UNCACHED");
  UNSCOPED_INFO("bits without a name");
  CHECK(Flags(0x101) == "ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_CACHED|0x100");
  UNSCOPED_INFO("no bit with a name");
  CHECK(Flags(0x300) == "768");
  UNSCOPED_INFO("no flags");
  CHECK(Flags(0) == "0");
}

TEST_CASE("Level Zero trace printing: enumerations", "[LevelZero][printArguments]") {
  UNSCOPED_INFO("a result");
  CHECK(PrintedArgument(Argument<ze_result_t>(ZE_RESULT_ERROR_DEVICE_LOST)) ==
        "ZE_RESULT_ERROR_DEVICE_LOST");
  UNSCOPED_INFO("a value without a name");
  CHECK(PrintedArgument(Argument<ze_result_t>(static_cast<ze_result_t>(12345))) == "12345");
  UNSCOPED_INFO("a version");
  CHECK(PrintedArgument(Argument<ze_api_version_t>(ZE_API_VERSION_1_3)) == "ZE_API_VERSION_1_3");
  UNSCOPED_INFO("an array of enumerants");
  CHECK(PrintedArgument(ArrayArgument<ze_command_queue_mode_t>(
            std::vector<ze_command_queue_mode_t>{ZE_COMMAND_QUEUE_MODE_DEFAULT,
                                                 ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS}
                .data(),
            2)) == "[ZE_COMMAND_QUEUE_MODE_DEFAULT, ZE_COMMAND_QUEUE_MODE_ASYNCHRONOUS]");
}

TEST_CASE("Level Zero trace printing: arrays", "[LevelZero][printArguments]") {
  UNSCOPED_INFO("text up to its terminator");
  CHECK(PrintedArgument(ArrayArgument<char>("kernel", NullTerminated)) == "\"kernel\"");
  UNSCOPED_INFO("a null pointer");
  CHECK(PrintedArgument(ArrayArgument<uint32_t>()) == "nullptr");
  std::vector<uint32_t> numbers(70, 1);
  UNSCOPED_INFO("a long list is cut");
  CHECK(PrintedArgument(ArrayArgument<uint32_t>(numbers.data(), 3)) == "[1, 1, 1]");
  const std::string cut = PrintedArgument(ArrayArgument<uint32_t>(numbers.data(), numbers.size()));
  UNSCOPED_INFO("the elements that are not printed are counted");
  CHECK(cut.substr(cut.size() - 8) == "...(+6)]");
  const uint8_t bytes[3]{1, 2, 3};
  UNSCOPED_INFO("memory as its size");
  CHECK(Printed([&](FastOStream& stream) {
          PrintBytes(stream, ArrayArgument<uint8_t>(bytes, 3));
        }) == "data[count=3]");
  HandleArrayArgument<ze_event_handle_t> events(std::vector<ze_event_handle_t>(2).data(), 2);
  events.Key = {4, 0};
  UNSCOPED_INFO("objects as their keys");
  CHECK(PrintedArgument(events) == "[O4, O0]");
  UNSCOPED_INFO("an address");
  CHECK(PrintedArgument(MemoryArgument(reinterpret_cast<const void*>(0xFF00))) == "0xff00");
}

TEST_CASE("Level Zero trace printing: structures", "[LevelZero][printArguments]") {
  UNSCOPED_INFO("a structure held as its bytes");
  CHECK(
      PrintedArgument(Structure<ze_group_count_t>(ze_group_count_t{1, 2, 3}, CaptureScope::All)) ==
      "{groupCountX=1, groupCountY=2, groupCountZ=3}");

  ze_relaxed_allocation_limits_exp_desc_t limits{
      ZE_STRUCTURE_TYPE_RELAXED_ALLOCATION_LIMITS_EXP_DESC, nullptr,
      ZE_RELAXED_ALLOCATION_LIMITS_EXP_FLAG_MAX_SIZE};
  ze_device_mem_alloc_desc_t desc{ZE_STRUCTURE_TYPE_DEVICE_MEM_ALLOC_DESC, &limits,
                                  ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_CACHED, 2};
  UNSCOPED_INFO("a structure with a chain");
  CHECK(PrintedArgument(Structure<ze_device_mem_alloc_desc_t>(desc, CaptureScope::All)) ==
        "{stype=ZE_STRUCTURE_TYPE_DEVICE_MEM_ALLOC_DESC, "
        "pNext={stype=ZE_STRUCTURE_TYPE_RELAXED_ALLOCATION_LIMITS_EXP_DESC, pNext=nullptr, "
        "flags=ZE_RELAXED_ALLOCATION_LIMITS_EXP_FLAG_MAX_SIZE}, "
        "flags=ZE_DEVICE_MEM_ALLOC_FLAG_BIAS_CACHED, ordinal=2}");
}

TEST_CASE("Level Zero trace printing: custom arguments", "[LevelZero][printArguments]") {
  const uint64_t address = 0x1000;
  UNSCOPED_INFO("a kernel argument of the size of a number");
  CHECK(PrintedArgument(KernelArgumentValue(&address, sizeof(address), CaptureScope::All)) ==
        "0x1000");
  const uint8_t bytes[16]{};
  UNSCOPED_INFO("a larger kernel argument");
  CHECK(PrintedArgument(KernelArgumentValue(bytes, sizeof(bytes), CaptureScope::All)) ==
        "data[count=16]");
  KernelArgumentValue image(&address, sizeof(address), CaptureScope::All);
  image.Object = KernelArgumentObject::Image;
  image.Key = 5;
  UNSCOPED_INFO("an image");
  CHECK(PrintedArgument(image) == "O5");
  UNSCOPED_INFO("a local memory size");
  CHECK(PrintedArgument(KernelArgumentValue(nullptr, 64, CaptureScope::All)) == "nullptr");

  ModuleConstantsArgument constants;
  constants.HasValue = true;
  constants.Ids = {0, 3};
  const uint32_t first = 20;
  const uint64_t second = 80;
  constants.Values.emplace_back(reinterpret_cast<const uint8_t*>(&first), sizeof(first));
  constants.Values.emplace_back(reinterpret_cast<const uint8_t*>(&second), sizeof(second));
  UNSCOPED_INFO("specialization constants");
  CHECK(PrintedArgument(constants) == "[{id=0, value=0x14}, {id=3, value=0x50}]");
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

TEST_CASE("Level Zero trace printing: commands", "[LevelZero][printArguments]") {
  zeCommandListCloseCommand close;
  close.m_Key = 7;
  close.m_ThreadId = 1;
  close.m_hCommandList.Key = 3;
  close.m_Return.Value = ZE_RESULT_SUCCESS;
  UNSCOPED_INFO("a command");
  CHECK(Traced(close) == "7 T1 zeCommandListClose(O3) = ZE_RESULT_SUCCESS\n");

  UnsupportedCommand unsupported(2, "zesDeviceReset");
  unsupported.m_Key = 8;
  UNSCOPED_INFO("a command that is not captured");
  CHECK(Traced(unsupported) == "8 T2 zesDeviceReset()\n");

  MemoryUpdateCommand update(3);
  update.m_Key = 9;
  update.m_Address = 0xA000;
  update.m_Regions.push_back({0x10, 4});
  update.m_Data.resize(4);
  UNSCOPED_INFO("an update of memory");
  CHECK(Traced(update) == "9 T3 MemoryUpdateCommand(0xa000, [+0x10 data[count=4]])\n");
}

} // namespace
} // namespace gits::levelzero
