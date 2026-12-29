// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "statisticsLayer.h"
#include "commandsAuto.h"

#include "yaml-cpp/yaml.h"

#include <catch2/catch_test_macros.hpp>

#include <atomic>
#include <filesystem>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Checks the layer with commands made by the test and a message bus of its own. It needs no
// OpenCL driver.

namespace gits::opencl {

// Whether the layer counted a call: the calls that come at the same time as the stop are counted
// or not, which the written counts alone do not tell.
class StatisticsLayerTest {
public:
  static bool Count(StatisticsLayer& layer, const Command& command) {
    return layer.Count(command);
  }
};

namespace {

// A layer of the player or of the recorder that writes to a file of its own, given the commands
// through the base class, as the player and the recorder give them.
struct Fixture {
  Fixture(const char* name, bool isCapture, bool isRecording) {
    output = std::filesystem::temp_directory_path() / "gits_statistics_test" /
             (std::string(name) + ".yml");
    std::filesystem::create_directories(output.parent_path());
    std::error_code error;
    std::filesystem::remove(output, error);
    StatisticsConfig config;
    config.Output = output.string();
    config.IsCapture = isCapture;
    config.IsRecording = isRecording;
    layer = std::make_unique<StatisticsLayer>(config, bus);
  }

  void Finish() {
    clFinishCommand command(1, nullptr);
    Layer& base = *layer;
    base.Pre(command);
    base.Post(command);
  }

  void Publish(PublisherId publisher, TopicId topic) {
    bus.publish({publisher, topic}, std::make_shared<Message>());
  }

  // The number of calls the file holds, or -1 if there is no file.
  int CallsNum() const {
    if (!std::filesystem::exists(output)) {
      return -1;
    }
    return YAML::LoadFile(output.string())["Statistics"]["CallsNum"].as<int>();
  }

  // The names and numbers of the ApiCalls section, in the order of the file.
  std::vector<std::pair<std::string, unsigned>> Calls() const {
    std::vector<std::pair<std::string, unsigned>> calls;
    for (const YAML::Node& call : YAML::LoadFile(output.string())["ApiCalls"]["OpenCL"]) {
      calls.emplace_back(call["Name"].as<std::string>(), call["Num"].as<unsigned>());
    }
    return calls;
  }

  MessageBus bus;
  std::filesystem::path output;
  std::unique_ptr<StatisticsLayer> layer;
};

TEST_CASE("OpenCL statistics writes player calls at exit", "[OpenCL][statistics]") {
  Fixture fixture("player", false, false);
  fixture.Finish();
  fixture.Finish();
  UNSCOPED_INFO("nothing is written before the exit");
  CHECK(fixture.CallsNum() == -1);
  fixture.Publish(PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT);
  UNSCOPED_INFO("the player writes every call at the exit");
  CHECK(fixture.CallsNum() == 2);
}

// A command that is not enabled for capture is counted by its name, the markers GITS adds are
// not counted, and the file lists the commands in the order of their names.
TEST_CASE("OpenCL statistics lists commands by name", "[OpenCL][statistics]") {
  Fixture fixture("names", false, false);
  Layer& base = *fixture.layer;
  fixture.Finish();
  UnsupportedCommand unsupported(1, "clCreateTEST");
  base.Post(unsupported);
  base.Post(unsupported);
  BlockingCallReturnedCommand marker(1, 0);
  base.Post(marker);
  clFlushCommand flush(1, nullptr);
  base.Post(flush);
  fixture.Publish(PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT);
  const std::vector<std::pair<std::string, unsigned>> expected = {
      {"clCreateTEST", 2}, {"clFinish", 1}, {"clFlush", 1}};
  UNSCOPED_INFO("the calls are listed by name");
  CHECK(fixture.Calls() == expected);
  UNSCOPED_INFO("every call is counted once");
  CHECK(fixture.CallsNum() == 4);
  UNSCOPED_INFO("each command is listed once");
  CHECK(YAML::LoadFile(fixture.output.string())["Statistics"]["ApiFunctionsNum"].as<int>() == 3);
}

// The threads of the application call commands at the same time.
TEST_CASE("OpenCL statistics counts calls on every thread", "[OpenCL][statistics]") {
  constexpr int threadCount = 8;
  constexpr int callsPerThread = 20000;
  Fixture fixture("threads", false, false);
  std::vector<std::thread> threads;
  for (int i = 0; i < threadCount; ++i) {
    threads.emplace_back([&fixture, i] {
      Layer& base = *fixture.layer;
      clFinishCommand finish(1, nullptr);
      UnsupportedCommand unsupported(1, "clCreateTEST");
      for (int call = 0; call < callsPerThread; ++call) {
        if (i % 2 == 0) {
          base.Post(finish);
        } else {
          base.Post(unsupported);
        }
      }
    });
  }
  for (std::thread& thread : threads) {
    thread.join();
  }
  fixture.Publish(PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT);
  const unsigned half = threadCount / 2 * callsPerThread;
  const std::vector<std::pair<std::string, unsigned>> expected = {{"clCreateTEST", half},
                                                                  {"clFinish", half}};
  UNSCOPED_INFO("no call of any thread is lost");
  CHECK(fixture.Calls() == expected);
  UNSCOPED_INFO("the total is that of every thread");
  CHECK(fixture.CallsNum() == threadCount * callsPerThread);
}

// The counting stops while the threads of the application call commands: the file holds every
// call counted before the stop and none after it. With a stream the counts are written when it
// is saved, after more calls; without one, when the recorder closes.
void TestStopWhileCounting(bool isRecording, int round) {
  CAPTURE(isRecording, round);
  constexpr int threadCount = 8;
  const std::string name =
      std::string(isRecording ? "stop_stream_" : "stop_no_stream_") + std::to_string(round);
  Fixture fixture(name.c_str(), true, isRecording);
  std::atomic<int> running{};
  std::atomic<int> refused{};
  std::atomic<bool> done{};
  std::vector<std::pair<unsigned, unsigned>> counted(threadCount);
  std::vector<std::thread> threads;
  for (int i = 0; i < threadCount; ++i) {
    threads.emplace_back([&, i] {
      clFinishCommand finish(1, nullptr);
      UnsupportedCommand unsupported(1, "clCreateTEST");
      bool started = false;
      bool wasRefused = false;
      for (unsigned call = 0; !done.load(); ++call) {
        const bool indexed = call % 8 != 0;
        if (StatisticsLayerTest::Count(*fixture.layer, indexed ? static_cast<const Command&>(finish)
                                                               : unsupported)) {
          ++(indexed ? counted[i].first : counted[i].second);
        } else if (!wasRefused) {
          wasRefused = true;
          ++refused;
        }
        if (!started && call == 100) {
          started = true;
          ++running;
        }
      }
    });
  }
  while (running.load() != threadCount) {
    std::this_thread::yield();
  }
  fixture.Publish(PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER);
  while (refused.load() != threadCount) {
    std::this_thread::yield();
  }
  done = true;
  for (std::thread& thread : threads) {
    thread.join();
  }
  if (isRecording) {
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_STREAM_SAVED);
  }
  unsigned finishes = 0;
  unsigned unsupported = 0;
  for (const auto& [threadFinishes, threadUnsupported] : counted) {
    finishes += threadFinishes;
    unsupported += threadUnsupported;
  }
  const std::vector<std::pair<std::string, unsigned>> expected = {{"clCreateTEST", unsupported},
                                                                  {"clFinish", finishes}};
  UNSCOPED_INFO("the file holds the calls counted before the stop");
  CHECK(fixture.Calls() == expected);
  UNSCOPED_INFO("the total is that of the calls counted before the stop");
  CHECK(fixture.CallsNum() == static_cast<int>(finishes + unsupported));
}

// A plugin closes the recorder before the application exits; the stream holds the commands up
// to the close.
TEST_CASE("OpenCL statistics stops counting at recorder close", "[OpenCL][statistics]") {
  {
    Fixture fixture("close_stream", true, true);
    fixture.Finish();
    fixture.Publish(PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER);
    fixture.Finish();
    UNSCOPED_INFO("nothing is written before the stream is saved");
    CHECK(fixture.CallsNum() == -1);
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_STREAM_SAVED);
    fixture.Finish();
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT);
    UNSCOPED_INFO("the commands after the close of the recorder are left out");
    CHECK(fixture.CallsNum() == 1);
  }
  {
    Fixture fixture("close_no_stream", true, false);
    fixture.Finish();
    fixture.Publish(PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER);
    UNSCOPED_INFO("without a stream the results are written when the recorder closes");
    CHECK(fixture.CallsNum() == 1);
    fixture.Finish();
    std::filesystem::remove(fixture.output);
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT);
    UNSCOPED_INFO("the results are written once");
    CHECK(fixture.CallsNum() == -1);
  }
  {
    Fixture fixture("exit_no_stream", true, false);
    fixture.Finish();
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT);
    UNSCOPED_INFO("without a stream or a close the results are written at the exit");
    CHECK(fixture.CallsNum() == 1);
  }
}

TEST_CASE("OpenCL statistics stops while threads count calls", "[OpenCL][statistics]") {
  for (int round = 0; round < 20; ++round) {
    TestStopWhileCounting(true, round);
    TestStopWhileCounting(false, round);
  }
}

} // namespace
} // namespace gits::opencl
