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

#include <filesystem>
#include <iostream>
#include <memory>
#include <string>

// Checks the layer with commands made by the test and a message bus of its own. It needs no
// OpenCL driver.

namespace gits::opencl {
namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED " << what << std::endl;
  }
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

// A plugin closes the recorder before the application exits; the stream holds the commands up
// to the close.
void TestRecorderClose() {
  {
    Fixture fixture("close_stream", true, true);
    fixture.Finish();
    fixture.Publish(PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER);
    fixture.Finish();
    Check("nothing is written before the stream is saved", fixture.CallsNum() == -1);
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_STREAM_SAVED);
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
} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  std::error_code error;
  std::filesystem::create_directories(
      std::filesystem::temp_directory_path() / "gits_statistics_test", error);
  TestPlayer();
  TestRecorderClose();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All checks passed" << std::endl;
  return 0;
}
