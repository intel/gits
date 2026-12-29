// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "cpuFrameBenchmarkService.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// Checks the frame times the player writes, with a message bus of the test's own.

namespace gits::vulkan {
namespace {

// The frame times of the rows of `path`.
std::vector<double> FrameTimes(const std::filesystem::path& path) {
  std::ifstream file(path);
  std::vector<double> times;
  std::string line;
  std::getline(file, line);
  while (std::getline(file, line)) {
    times.push_back(std::stod(line.substr(line.find(',') + 1)));
  }
  return times;
}

void EndFrame(MessageBus& bus, unsigned frame) {
  std::this_thread::sleep_for(std::chrono::milliseconds(2));
  bus.publish({PUBLISHER_PLAYER, TOPIC_FRAME_END}, std::make_shared<FrameEndMessage>(frame));
}

std::vector<double> Replay(bool framesBeforeStart) {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "gits_vulkan_benchmark_test.csv";
  std::error_code error;
  std::filesystem::remove(path, error);
  MessageBus bus;
  BenchmarkConfig config;
  config.Output = path.string();
  {
    CpuFrameBenchmarkService service(config, bus);
    if (framesBeforeStart) {
      EndFrame(bus, 1);
    }
    service.OnStart();
    EndFrame(bus, framesBeforeStart ? 2 : 1);
    EndFrame(bus, framesBeforeStart ? 3 : 2);
    bus.publish({PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT}, std::make_shared<Message>());
  }
  std::vector<double> times = FrameTimes(path);
  std::filesystem::remove(path, error);
  return times;
}

TEST_CASE("Vulkan frame benchmark uses the first instance as its baseline", "[Vulkan][benchmark]") {
  SECTION("The first frame starts at instance creation") {
    const auto times = Replay(false);
    REQUIRE(times.size() == 2);
    CHECK(times[0] > 0.0);
    CHECK(times[1] > 0.0);
  }
  SECTION("Another API ended the first frame before instance creation") {
    const auto times = Replay(true);
    REQUIRE(times.size() == 3);
    CHECK(times[0] == 0.0);
    CHECK(times[1] > 0.0);
    CHECK(times[2] > 0.0);
  }
}

} // namespace
} // namespace gits::vulkan
