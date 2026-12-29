// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "statisticsLayer.h"
#include "commandsAuto.h"
#include "commandsCustom.h"

#include "yaml-cpp/yaml.h"

#include <atomic>
#include <filesystem>
#include <iostream>
#include <memory>
#include <string>
#include <thread>
#include <utility>
#include <vector>

// Checks the layer with commands made by the test and a message bus of its own. It needs no
// Level Zero driver.

namespace gits::levelzero {

// Whether the layer counted a call: the calls that come at the same time as the stop are counted
// or not, which the written counts alone do not tell.
class StatisticsLayerTest {
public:
  static bool Count(StatisticsLayer& layer, const Command& command) {
    return layer.Count(command);
  }
};

namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED " << what << std::endl;
  }
}

// The names and numbers of the ApiCalls section.
using CallCounts = std::vector<std::pair<std::string, uint64_t>>;

std::filesystem::path TempDirectory() {
  return std::filesystem::temp_directory_path() / "gits_statistics_test";
}

// A layer of the player or of the recorder that writes to a file of its own, given the commands
// through the base class, as the player and the recorder give them.
struct Fixture {
  Fixture(const char* name, bool isCapture, bool isRecording) {
    output = std::filesystem::temp_directory_path() / "gits_statistics_test" /
             (std::string(name) + ".yml");
    std::error_code error;
    std::filesystem::remove(output, error);
    StatisticsConfig config;
    config.Output = output.string();
    config.IsCapture = isCapture;
    config.IsRecording = isRecording;
    layer = std::make_unique<StatisticsLayer>(config, bus);
  }

  template <typename T>
  void Give(T& command) {
    Layer& base = *layer;
    base.Pre(command);
    base.Post(command);
  }

  void Finish() {
    zeCommandListCloseCommand command(1, nullptr);
    Give(command);
  }

  // The calls of a command the file holds, or -1 if there is none.
  int Num(const char* name) const {
    for (const auto& [callName, num] : Calls()) {
      if (callName == name) {
        return static_cast<int>(num);
      }
    }
    return -1;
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
  CallCounts Calls() const {
    CallCounts calls;
    for (const YAML::Node& call : YAML::LoadFile(output.string())["ApiCalls"]["LevelZero"]) {
      calls.emplace_back(call["Name"].as<std::string>(), call["Num"].as<uint64_t>());
    }
    return calls;
  }

  MessageBus bus;
  std::filesystem::path output;
  std::unique_ptr<StatisticsLayer> layer;
};

void TestPlayer() {
  Fixture fixture("player", false, false);
  fixture.Finish();
  fixture.Finish();
  Check("nothing is written before the exit", fixture.CallsNum() == -1);
  fixture.Publish(PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT);
  Check("the player writes every call at the exit", fixture.CallsNum() == 2);
}

void TestCommandKinds() {
  Fixture fixture("kinds", false, false);
  fixture.Finish();
  UnsupportedCommand unsupported(1, "zeUnsupportedFunction");
  fixture.Give(unsupported);
  MemoryUpdateCommand update(1);
  fixture.Give(update);
  fixture.Publish(PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT);
  Check("memory updates are not counted", fixture.CallsNum() == 2);
  Check("a command is counted by its name", fixture.Num("zeCommandListClose") == 1);
  Check("a command that is not supported is counted by its name",
        fixture.Num("zeUnsupportedFunction") == 1);
}

// A command that is not enabled for capture is counted by its name, the markers GITS adds are
// not counted, and the file lists the commands in the order of their names.
void TestNames() {
  Fixture fixture("names", false, false);
  fixture.Finish();
  UnsupportedCommand unsupported(1, "zeUnsupportedFunction");
  fixture.Give(unsupported);
  fixture.Give(unsupported);
  BlockingCallReturnedCommand marker(1, 0);
  fixture.Give(marker);
  zeCommandListResetCommand reset(1, nullptr);
  fixture.Give(reset);
  fixture.Publish(PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT);
  const CallCounts expected = {
      {"zeCommandListClose", 1}, {"zeCommandListReset", 1}, {"zeUnsupportedFunction", 2}};
  Check("the calls are listed by name", fixture.Calls() == expected);
  Check("every call is counted once", fixture.CallsNum() == 4);
  Check("each command is listed once",
        YAML::LoadFile(fixture.output.string())["Statistics"]["ApiFunctionsNum"].as<int>() == 3);
}

// The threads of the application call commands at the same time.
void TestThreads() {
  constexpr int threadCount = 8;
  constexpr int callsPerThread = 20000;
  Fixture fixture("threads", false, false);
  std::vector<std::thread> threads;
  for (int i = 0; i < threadCount; ++i) {
    threads.emplace_back([&fixture, i] {
      Layer& base = *fixture.layer;
      zeCommandListCloseCommand close(1, nullptr);
      UnsupportedCommand unsupported(1, "zeUnsupportedFunction");
      for (int call = 0; call < callsPerThread; ++call) {
        if (i % 2 == 0) {
          base.Post(close);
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
  const CallCounts expected = {{"zeCommandListClose", half}, {"zeUnsupportedFunction", half}};
  Check("no call of any thread is lost", fixture.Calls() == expected);
  Check("the total is that of every thread", fixture.CallsNum() == threadCount * callsPerThread);
}

// The counting stops while the threads of the application call commands: the file holds every
// call counted before the stop and none after it. With a stream the counts are written when it
// is saved, after more calls; without one, when the recorder closes.
void TestStopWhileCounting(bool isRecording, int round) {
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
      zeCommandListCloseCommand close(1, nullptr);
      UnsupportedCommand unsupported(1, "zeUnsupportedFunction");
      bool started = false;
      bool wasRefused = false;
      for (unsigned call = 0; !done.load(); ++call) {
        const bool indexed = call % 8 != 0;
        if (StatisticsLayerTest::Count(*fixture.layer, indexed ? static_cast<const Command&>(close)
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
  if (isRecording) {
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_RECORDER_CLOSING);
  } else {
    fixture.Publish(PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER);
  }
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
  unsigned closes = 0;
  unsigned unsupported = 0;
  for (const auto& [threadCloses, threadUnsupported] : counted) {
    closes += threadCloses;
    unsupported += threadUnsupported;
  }
  const CallCounts expected = {{"zeCommandListClose", closes},
                               {"zeUnsupportedFunction", unsupported}};
  Check("the file holds the calls counted before the stop", fixture.Calls() == expected);
  Check("the total is that of the calls counted before the stop",
        fixture.CallsNum() == static_cast<int>(closes + unsupported));
}

// A plugin closes the recorder before the application exits; the stream holds the commands up
// to the close.
void TestRecorderClose() {
  {
    Fixture fixture("close_stream", true, true);
    fixture.Finish();
    // The recorder handles the request first, publishing both notifications before returning.
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_RECORDER_CLOSING);
    std::thread([&] { fixture.Finish(); }).join();
    Check("nothing is written before the stream is saved", fixture.CallsNum() == -1);
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_STREAM_SAVED);
    fixture.Publish(PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER);
    fixture.Finish();
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT);
    Check("the commands after the close of the recorder are left out", fixture.CallsNum() == 1);
  }
  {
    Fixture fixture("close_no_stream", true, false);
    fixture.Finish();
    fixture.Publish(PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER);
    Check("without a stream the results are written when the recorder closes",
          fixture.CallsNum() == 1);
    fixture.Finish();
    std::filesystem::remove(fixture.output);
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT);
    Check("the results are written once", fixture.CallsNum() == -1);
  }
  {
    Fixture fixture("exit_no_stream", true, false);
    fixture.Finish();
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT);
    Check("without a stream or a close the results are written at the exit",
          fixture.CallsNum() == 1);
  }
}

} // namespace
} // namespace gits::levelzero

int main() {
  using namespace gits::levelzero;
  std::error_code error;
  std::filesystem::create_directories(
      std::filesystem::temp_directory_path() / "gits_statistics_test", error);
  TestPlayer();
  TestCommandKinds();
  TestNames();
  TestThreads();
  for (int round = 0; round < 20; ++round) {
    TestStopWhileCounting(true, round);
    TestStopWhileCounting(false, round);
  }
  TestRecorderClose();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All checks passed" << std::endl;
  return 0;
}
