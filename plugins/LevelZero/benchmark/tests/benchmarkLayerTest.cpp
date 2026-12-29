// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "benchmarkLayer.h"
#include "commandsAuto.h"
#include "commandsCustom.h"

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <latch>
#include <memory>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

// Checks the service with times of the test's choosing, and the layer with commands made by
// the test and a message bus of its own. It needs no Level Zero driver.

namespace gits::levelzero {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED " << what << std::endl;
  }
}

bool Near(double value, double expected) {
  return std::abs(value - expected) < 1e-9;
}

std::vector<std::string> Lines(std::istream& stream) {
  std::vector<std::string> lines;
  for (std::string line; std::getline(stream, line);) {
    lines.push_back(line);
  }
  return lines;
}

std::vector<std::string> Lines(const std::string& text) {
  std::istringstream stream(text);
  return Lines(stream);
}

std::vector<std::string> FileLines(const std::filesystem::path& path) {
  std::ifstream file(path);
  return Lines(file);
}

std::filesystem::path TempDirectory() {
  return std::filesystem::temp_directory_path() / "gits_levelzero_benchmark_test";
}

std::filesystem::path TempPath(const char* name) {
  const auto path = TempDirectory() / name;
  std::error_code error;
  std::filesystem::remove(path, error);
  return path;
}

std::vector<std::string> LaunchTimes(CpuLaunchBenchmarkService& service) {
  std::ostringstream csv;
  service.WriteLaunchTimes(csv);
  return Lines(csv.str());
}

// Launches appended 1, 2, 3, 4 and 5 s after the one before, the first 1 s after the start.
void AddLaunches(CpuLaunchBenchmarkService& service, Clock::time_point start) {
  service.OnStart(start);
  Clock::time_point appended = start;
  for (int launch = 1; launch <= 5; ++launch) {
    appended += milliseconds(1000 * launch);
    service.OnLaunchAppended(launch * 10, appended);
  }
}

void TestLaunchTimes() {
  CpuLaunchBenchmarkService service(2);
  const Clock::time_point start{};
  Check("the service has not started before the first command", !service.HasStarted());
  AddLaunches(service, start + milliseconds(1000));
  Check("the service has started", service.HasStarted());
  service.OnStart(start + milliseconds(50000));

  Check("one row per launch and a header",
        LaunchTimes(service) ==
            std::vector<std::string>{"Launch#,Time[sec]", "1,1", "2,2", "3,3", "4,4", "5,5"});

  const LaunchBenchmarkSummary summary = service.GetSummary();
  Check("all launches are counted", summary.Launches == 5);
  Check("each launch counts as one command at the same time",
        summary.Commands == 5 && Near(summary.CommandsSec, 15.0));
  Check("the window starts at the append of the last warm-up launch",
        summary.HasWindow && summary.MeasuredLaunches == 3 && Near(summary.WindowSec, 12.0));
}

// Launches of several threads, whose appends overlap and return out of the order of the stream.
void TestLaunchOrder() {
  CpuLaunchBenchmarkService service(1);
  const Clock::time_point start{};
  service.OnStart(start);
  service.OnLaunchAppended(30, start + milliseconds(3000));
  service.OnLaunchAppended(10, start + milliseconds(1000));
  service.OnLaunchAppended(20, start + milliseconds(4000));
  Check("launches are in the order of their keys, and one that returned first takes no time",
        LaunchTimes(service) == std::vector<std::string>{"Launch#,Time[sec]", "1,1", "2,3", "3,0"});
  const LaunchBenchmarkSummary summary = service.GetSummary();
  Check("the window ends with the latest return of a launch after the warm-up",
        summary.HasWindow && summary.MeasuredLaunches == 2 && Near(summary.WindowSec, 3.0));
}

void TestWarmup() {
  {
    CpuLaunchBenchmarkService service(0);
    AddLaunches(service, Clock::time_point{});
    const LaunchBenchmarkSummary summary = service.GetSummary();
    Check("without warm-up the window leaves out the first launch",
          summary.HasWindow && summary.MeasuredLaunches == 4 && Near(summary.WindowSec, 14.0));
  }
  {
    CpuLaunchBenchmarkService service(5);
    AddLaunches(service, Clock::time_point{});
    const LaunchBenchmarkSummary summary = service.GetSummary();
    Check("no window without launches after the warm-up",
          summary.Launches == 5 && !summary.HasWindow);
  }
  {
    CpuLaunchBenchmarkService service(3);
    Check("no launches writes the header only",
          LaunchTimes(service) == std::vector<std::string>{"Launch#,Time[sec]"});
    Check("no launches has no window", !service.GetSummary().HasWindow);
  }
}

void TestCommandsTime() {
  CpuLaunchBenchmarkService service(3);
  const Clock::time_point start{};
  service.OnStart(start + milliseconds(1000));
  service.OnCommandEnd(start + milliseconds(4000));
  service.OnCommandEnd(start + milliseconds(2000));
  service.OnCommandEnd(start + milliseconds(3000));
  const LaunchBenchmarkSummary summary = service.GetSummary();
  Check("every command is counted", summary.Commands == 3);
  Check("the time of the commands ends with the latest end", Near(summary.CommandsSec, 3.0));
}

// Calls that began before the service stopped and return after it.
void TestStop() {
  CpuLaunchBenchmarkService service(0);
  const Clock::time_point start{};
  service.OnStart(start);
  service.OnLaunchAppended(20, start + milliseconds(2000));
  service.Stop();
  service.OnLaunchAppended(10, start + milliseconds(1000));
  service.OnCommandEnd(start + milliseconds(5000));
  const LaunchBenchmarkSummary summary = service.GetSummary();
  Check("a launch after the stop, also one of an earlier key, is neither timed nor summed up",
        LaunchTimes(service) == std::vector<std::string>{"Launch#,Time[sec]", "1,2"} &&
            summary.Launches == 1);
  Check("nor is a command that ended after the stop",
        service.Stopped() && summary.Commands == 1 && Near(summary.CommandsSec, 2.0));
}

void TestConcurrentStop() {
  CpuLaunchBenchmarkService service(0);
  const Clock::time_point start{};
  service.OnStart(start);
  std::latch first(1);
  std::thread commands([&] {
    service.OnLaunchAppended(1, start + milliseconds(1));
    first.count_down();
    for (int i = 2; i <= 10000; ++i) {
      if (i % 2 == 0) {
        service.OnCommandEnd(start + milliseconds(i));
      } else {
        service.OnLaunchAppended(i, start + milliseconds(i));
      }
    }
  });
  first.wait();
  service.Stop();
  const auto summary = service.GetSummary();
  commands.join();
  Check("the stop includes each odd-numbered command and its launch together",
        summary.Launches == (summary.Commands + 1) / 2);
  Check("the count and the last end time stop at the same command",
        summary.Commands > 0 && Near(summary.CommandsSec, summary.Commands * 0.001) &&
            service.GetSummary().Commands == summary.Commands);
}

// A layer of the player, or of the recorder, that writes to files of its own, given the commands
// through the base class, as the player and the recorder give them.
struct Fixture {
  explicit Fixture(const char* name, bool isCapture = false, bool isRecording = false) {
    output = TempPath((std::string(name) + ".csv").c_str());
    BenchmarkConfig config;
    config.Output = output.string();
    config.WarmupLaunches = 0;
    config.IsCapture = isCapture;
    config.IsRecording = isRecording;
    layer = std::make_unique<BenchmarkLayer>(config, bus);
  }

  template <typename CommandType>
  void Run(CommandType& command) {
    Layer& base = *layer;
    base.Pre(command);
    base.Post(command);
  }

  void Append(ze_result_t result, uint64_t key = 0) {
    const ze_group_count_t groups{1, 1, 1};
    zeCommandListAppendLaunchKernelCommand command(1, nullptr, nullptr, &groups, nullptr, 0,
                                                   nullptr);
    command.m_Key = key;
    command.m_Return.Value = result;
    Run(command);
  }

  void Exit() {
    Publish(PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT);
  }

  void Publish(PublisherId publisher, TopicId topic) {
    bus.publish({publisher, topic}, std::make_shared<Message>());
  }

  MessageBus bus;
  std::filesystem::path output;
  std::unique_ptr<BenchmarkLayer> layer;
};

void TestLayerLaunches() {
  Fixture fixture("launches");
  zeCommandListCloseCommand close(1, nullptr);
  close.m_Return.Value = ZE_RESULT_SUCCESS;
  zeCommandQueueExecuteCommandListsCommand execute(1, nullptr, 0, nullptr, nullptr);
  execute.m_Return.Value = ZE_RESULT_SUCCESS;
  MemoryUpdateCommand update(1);
  fixture.Run(close);
  fixture.Append(ZE_RESULT_SUCCESS);
  fixture.Run(execute);
  fixture.Run(update);
  fixture.Append(ZE_RESULT_ERROR_INVALID_ARGUMENT);
  fixture.Run(close);
  fixture.Append(ZE_RESULT_SUCCESS);
  Check("nothing is written before the exit", !std::filesystem::exists(fixture.output));
  fixture.Exit();
  const auto lines = FileLines(fixture.output);
  Check("a launch is each append of a kernel, whatever it returned",
        lines.size() == 4 && lines[0] == "Launch#,Time[sec]" && lines[1].rfind("1,", 0) == 0 &&
            lines[2].rfind("2,", 0) == 0 && lines[3].rfind("3,", 0) == 0);

  std::filesystem::remove(fixture.output);
  fixture.Exit();
  Check("the results are written once", !std::filesystem::exists(fixture.output));
}

void TestLaunchCommands() {
  Fixture fixture("commands");
  const ze_group_count_t groups{1, 1, 1};
  zeCommandListAppendLaunchKernelWithParametersCommand withParameters(1, nullptr, nullptr, &groups,
                                                                      nullptr, nullptr, 0, nullptr);
  zeCommandListAppendLaunchCooperativeKernelCommand cooperative(1, nullptr, nullptr, &groups,
                                                                nullptr, 0, nullptr);
  zeCommandListAppendLaunchKernelIndirectCommand indirect(1, nullptr, nullptr, &groups, nullptr, 0,
                                                          nullptr);
  zeCommandListAppendLaunchMultipleKernelsIndirectCommand multiple(1, nullptr, 0, nullptr, nullptr,
                                                                   &groups, nullptr, 0, nullptr);
  fixture.Append(ZE_RESULT_SUCCESS);
  fixture.Run(withParameters);
  fixture.Run(cooperative);
  fixture.Run(indirect);
  UnsupportedCommand unsupportedLaunch(1, "zeCommandListAppendLaunchKernelWithArguments");
  UnsupportedCommand unsupportedOther(1, "zeUnsupportedFunction");
  fixture.Run(multiple);
  fixture.Run(unsupportedLaunch);
  fixture.Run(unsupportedOther);
  fixture.Exit();
  Check("each command that appends kernels is a launch, also one GITS cannot record",
        FileLines(fixture.output).size() == 7);
}

void TestLayerKeys() {
  Fixture fixture("keys");
  fixture.Append(ZE_RESULT_SUCCESS, 7);
  fixture.Append(ZE_RESULT_SUCCESS, 4);
  fixture.Exit();
  const auto lines = FileLines(fixture.output);
  Check("the layer gives the service the command keys",
        lines.size() == 3 && lines[1].rfind("1,", 0) == 0 && lines[2] == "2,0");
}

// A plugin closes the recorder before the application exits; the stream holds the launches up
// to the close.
void TestRecorderClose() {
  {
    Fixture fixture("close_stream", true, true);
    fixture.Append(ZE_RESULT_SUCCESS, 1);
    fixture.Append(ZE_RESULT_SUCCESS, 2);
    // The recorder handles the request first, publishing both notifications before returning.
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_RECORDER_CLOSING);
    std::thread([&] { fixture.Append(ZE_RESULT_SUCCESS, 3); }).join();
    Check("nothing is written before the stream is saved",
          !std::filesystem::exists(fixture.output));
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_STREAM_SAVED);
    fixture.Publish(PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER);
    fixture.Append(ZE_RESULT_SUCCESS, 4);
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT);
    Check("the launches after the close of the recorder are left out",
          FileLines(fixture.output).size() == 3);
  }
  {
    Fixture fixture("close_no_stream", true, false);
    fixture.Append(ZE_RESULT_SUCCESS, 1);
    fixture.Publish(PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER);
    fixture.Append(ZE_RESULT_SUCCESS, 2);
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT);
    Check("without a stream the results are written when the recorder closes",
          FileLines(fixture.output).size() == 2);
  }
  {
    Fixture fixture("exit_no_stream", true, false);
    fixture.Append(ZE_RESULT_SUCCESS, 1);
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT);
    Check("without a stream or a close the results are written at the exit",
          FileLines(fixture.output).size() == 2);
  }
}

void TestLayerWithFrames() {
  Fixture fixture("shared");
  const std::filesystem::path launches = TempPath("shared_LevelZero.csv");
  BenchmarkWriter frames("OpenGL", BenchmarkWriter::Table::Frames, fixture.output.string(),
                         fixture.bus);
  fixture.Append(ZE_RESULT_SUCCESS);
  fixture.Exit();
  Check("the launches go next to the file of the frames of another API",
        FileLines(launches).size() == 2 && !std::filesystem::exists(fixture.output));
}

void TestLayerWithLaunchesOfOpenCL() {
  Fixture fixture("both");
  const std::filesystem::path launches = TempPath("both_LevelZero.csv");
  BenchmarkWriter opencl("OpenCL", BenchmarkWriter::Table::Launches, fixture.output.string(),
                         fixture.bus);
  fixture.Append(ZE_RESULT_SUCCESS);
  fixture.Exit();
  Check("the launches go next to the file of the launches of OpenCL",
        FileLines(launches).size() == 2 && !std::filesystem::exists(fixture.output));
}

} // namespace
} // namespace gits::levelzero

int main() {
  using namespace gits::levelzero;
  std::error_code error;
  std::filesystem::create_directories(TempDirectory(), error);
  TestLaunchTimes();
  TestLaunchOrder();
  TestWarmup();
  TestCommandsTime();
  TestStop();
  TestConcurrentStop();
  TestLayerLaunches();
  TestLaunchCommands();
  TestLayerKeys();
  TestRecorderClose();
  TestLayerWithFrames();
  TestLayerWithLaunchesOfOpenCL();
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All checks passed" << std::endl;
  return 0;
}
