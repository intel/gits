// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "../services/cpuFrameBenchmarkService.h"

#include <chrono>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <vector>

// Checks the frame times the player writes, with a message bus of the test's own.

namespace gits::vulkan {
namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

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

void TestStartBaseline() {
  const std::vector<double> times = Replay(false);
  Check("frame 1 runs from the creation of the first instance",
        times.size() == 2 && times[0] > 0.0 && times[1] > 0.0);
}

void TestFramesBeforeStart() {
  const std::vector<double> times = Replay(true);
  Check("frame 1 has no baseline when another API ended it before the first instance",
        times.size() == 3 && times[0] == 0.0 && times[1] > 0.0 && times[2] > 0.0);
}

} // namespace
} // namespace gits::vulkan

int main() {
  using namespace gits::vulkan;
  TestStartBaseline();
  TestFramesBeforeStart();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All Vulkan benchmark service tests passed" << std::endl;
  return 0;
}
