// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "../statisticsService.h"

#include "yaml-cpp/yaml.h"

#include <filesystem>
#include <functional>
#include <iostream>
#include <memory>
#include <string>
#include <vector>

// Checks the statistics the player writes, with a message bus of the test's own.

namespace gits::opengl {
namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

void EndFrame(MessageBus& bus, unsigned frame) {
  bus.publish({PUBLISHER_PLAYER, TOPIC_FRAME_END}, std::make_shared<FrameEndMessage>(frame));
}

// Replays `calls` on a service counting `names` and returns the written statistics.
YAML::Node Replay(const std::vector<std::string>& names,
                  const std::function<void(StatisticsService&, MessageBus&)>& calls) {
  const std::filesystem::path path =
      std::filesystem::temp_directory_path() / "gits_opengl_statistics_test.yml";
  std::error_code error;
  std::filesystem::remove(path, error);
  MessageBus bus;
  StatisticsConfig config;
  config.Output = path.string();
  {
    StatisticsService service(config, bus, names);
    calls(service, bus);
    bus.publish({PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT}, std::make_shared<Message>());
  }
  YAML::Node statistics = YAML::LoadFile(path.string());
  std::filesystem::remove(path, error);
  return statistics;
}

// Each call of the statistics as "Name Num FrNum MinPFr MaxPFr".
std::vector<std::string> Calls(const YAML::Node& statistics) {
  std::vector<std::string> calls;
  for (const YAML::Node& call : statistics["ApiCalls"]["OpenGL"]) {
    calls.push_back(call["Name"].as<std::string>() + " " + call["Num"].as<std::string>() + " " +
                    call["FrNum"].as<std::string>() + " " + call["MinPFr"].as<std::string>() + " " +
                    call["MaxPFr"].as<std::string>());
  }
  return calls;
}

// Two frames of commands 0 to 3 of {"glVertex2f", "glBegin", "glEnd", "glFlush"}, and commands
// counted by name after the last frame end.
void ReplayFrames(StatisticsService& service, MessageBus& bus) {
  service.Command(1, STATE_RESTORE_KEY_MASK | 1);
  service.Command(0, 2);
  service.Command(0, 3);
  service.Command(0, 4);
  EndFrame(bus, 1);
  service.Command(0, 5);
  service.Command(3, 6);
  service.Command(3, 7);
  EndFrame(bus, 2);
  service.Command("glEnd", 8);
  service.Command("glNotInTheListEXT", 9);
}

void TestFrames() {
  const YAML::Node statistics = Replay({"glVertex2f", "glBegin", "glEnd", "glFlush"}, ReplayFrames);
  Check("commands are sorted by name, and those first called after some frames have no calls in "
        "the frames before",
        Calls(statistics) ==
            std::vector<std::string>{"glBegin 1 1 0 1", "glEnd 1 0 0 0", "glFlush 2 1 0 2",
                                     "glNotInTheListEXT 1 0 0 0", "glVertex2f 4 2 1 3"});
  const YAML::Node summary = statistics["Statistics"];
  Check("the summary counts the commands, frames and calls",
        summary["ApiFunctionsNum"].as<unsigned>() == 5 &&
            summary["FramesNum"].as<unsigned>() == 2 && summary["CallsNum"].as<unsigned>() == 9 &&
            summary["StateInitCallsNum"].as<unsigned>() == 1);
}

void TestNoFrames() {
  const YAML::Node statistics =
      Replay({"glClear", "glBegin"}, [](StatisticsService& service, MessageBus&) {
        service.Command(1, 1);
        service.Command("glBegin", 2);
      });
  Check("a command of a stream without frames has no minimum calls per frame",
        Calls(statistics) == std::vector<std::string>{"glBegin 2 0 4294967295 0"});
}

} // namespace
} // namespace gits::opengl

int main() {
  using namespace gits::opengl;
  TestFrames();
  TestNoFrames();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All OpenGL statistics service tests passed" << std::endl;
  return 0;
}
