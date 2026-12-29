// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "benchmarkLayer.h"
#include "commandsAuto.h"

#include <catch2/catch_test_macros.hpp>

#include <chrono>
#include <cmath>
#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>
#include <vector>

// Checks the service with times of the test's choosing, and the layer with commands made by
// the test and a message bus of its own. It needs no OpenCL driver.

namespace gits::opencl {
namespace {

using Clock = std::chrono::steady_clock;
using std::chrono::milliseconds;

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

std::filesystem::path TempPath(const char* name) {
  const auto path = std::filesystem::temp_directory_path() / "gits_benchmark_test" / name;
  std::filesystem::create_directories(path.parent_path());
  std::error_code error;
  std::filesystem::remove(path, error);
  return path;
}

// Launches enqueued 1, 2, 3, 4 and 5 s after the one before, the first 1 s after the start.
void AddLaunches(CpuLaunchBenchmarkService& service, Clock::time_point start) {
  service.OnStart(start);
  Clock::time_point enqueued = start;
  for (int launch = 1; launch <= 5; ++launch) {
    enqueued += milliseconds(1000 * launch);
    service.OnLaunchEnqueued(launch * 10, enqueued);
  }
}

TEST_CASE("OpenCL benchmark measures launch times", "[OpenCL][benchmark]") {
  CpuLaunchBenchmarkService service(2);
  const Clock::time_point start{};
  UNSCOPED_INFO("the service has not started before the first command");
  CHECK(!service.HasStarted());
  AddLaunches(service, start + milliseconds(1000));
  UNSCOPED_INFO("the service has started");
  CHECK(service.HasStarted());
  service.OnStart(start + milliseconds(50000));

  std::ostringstream csv;
  service.WriteLaunchTimes(csv);
  const auto lines = Lines(csv.str());
  UNSCOPED_INFO("one row per launch and a header");
  CHECK(lines == std::vector<std::string>{"Launch#,Time[sec]", "1,1", "2,2", "3,3", "4,4", "5,5"});

  const LaunchBenchmarkSummary summary = service.GetSummary();
  UNSCOPED_INFO("all launches are counted");
  CHECK(summary.Launches == 5);
  UNSCOPED_INFO("the window starts at the enqueue of the last warm-up launch");
  CHECK((summary.HasWindow && summary.MeasuredLaunches == 3 && Near(summary.WindowSec, 12.0)));
}

// Launches of several threads, whose enqueues overlap and return out of the order of the stream.
TEST_CASE("OpenCL benchmark orders launches by command key", "[OpenCL][benchmark]") {
  CpuLaunchBenchmarkService service(1);
  const Clock::time_point start{};
  service.OnStart(start);
  service.OnLaunchEnqueued(30, start + milliseconds(3000));
  service.OnLaunchEnqueued(10, start + milliseconds(1000));
  service.OnLaunchEnqueued(20, start + milliseconds(4000));
  std::ostringstream csv;
  service.WriteLaunchTimes(csv);
  UNSCOPED_INFO(
      "launches are in the order of their keys, and one that returned first takes no time");
  CHECK(Lines(csv.str()) == std::vector<std::string>{"Launch#,Time[sec]", "1,1", "2,3", "3,0"});
  const LaunchBenchmarkSummary summary = service.GetSummary();
  UNSCOPED_INFO("the window ends with the latest return of a launch after the warm-up");
  CHECK((summary.HasWindow && summary.MeasuredLaunches == 2 && Near(summary.WindowSec, 3.0)));
}

TEST_CASE("OpenCL benchmark excludes warm-up launches", "[OpenCL][benchmark]") {
  {
    CpuLaunchBenchmarkService service(0);
    AddLaunches(service, Clock::time_point{});
    const LaunchBenchmarkSummary summary = service.GetSummary();
    UNSCOPED_INFO("without warm-up the window leaves out the first launch");
    CHECK((summary.HasWindow && summary.MeasuredLaunches == 4 && Near(summary.WindowSec, 14.0)));
  }
  {
    CpuLaunchBenchmarkService service(5);
    AddLaunches(service, Clock::time_point{});
    const LaunchBenchmarkSummary summary = service.GetSummary();
    UNSCOPED_INFO("no window without launches after the warm-up");
    CHECK((summary.Launches == 5 && !summary.HasWindow));
  }
  {
    CpuLaunchBenchmarkService service(3);
    std::ostringstream csv;
    service.WriteLaunchTimes(csv);
    UNSCOPED_INFO("no launches writes the header only");
    CHECK(Lines(csv.str()) == std::vector<std::string>{"Launch#,Time[sec]"});
    UNSCOPED_INFO("no launches has no window");
    CHECK(!service.GetSummary().HasWindow);
  }
}

TEST_CASE("OpenCL benchmark measures total command time", "[OpenCL][benchmark]") {
  CpuLaunchBenchmarkService service(3);
  const Clock::time_point start{};
  service.OnStart(start + milliseconds(1000));
  service.OnCommandEnd(start + milliseconds(4000));
  service.OnCommandEnd(start + milliseconds(2000));
  service.OnCommandEnd(start + milliseconds(3000));
  const LaunchBenchmarkSummary summary = service.GetSummary();
  UNSCOPED_INFO("every command is counted");
  CHECK(summary.Commands == 3);
  UNSCOPED_INFO("the time of the commands ends with the latest end");
  CHECK(Near(summary.CommandsSec, 3.0));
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

  void Enqueue(cl_int result, uint64_t key = 0) {
    const size_t size = 64;
    clEnqueueNDRangeKernelCommand command(1, nullptr, nullptr, 1, nullptr, &size, nullptr, 0,
                                          nullptr);
    command.m_Key = key;
    command.m_Return.Value = result;
    Run(command);
  }

  void Exit() {
    bus.publish({PUBLISHER_PLAYER, TOPIC_PROGRAM_EXIT}, std::make_shared<Message>());
  }

  void Publish(PublisherId publisher, TopicId topic) {
    bus.publish({publisher, topic}, std::make_shared<Message>());
  }

  MessageBus bus;
  std::filesystem::path output;
  std::unique_ptr<BenchmarkLayer> layer;
};

TEST_CASE("OpenCL benchmark writes launch rows on exit", "[OpenCL][benchmark]") {
  Fixture fixture("launches");
  clFinishCommand finish(1, nullptr);
  finish.m_Return.Value = CL_SUCCESS;
  clEnqueueTaskCommand task(1, nullptr, nullptr, 0, nullptr);
  task.m_Return.Value = CL_SUCCESS;
  fixture.Run(finish);
  fixture.Enqueue(CL_SUCCESS);
  fixture.Run(task);
  fixture.Enqueue(CL_INVALID_KERNEL);
  fixture.Run(finish);
  fixture.Enqueue(CL_SUCCESS);
  UNSCOPED_INFO("nothing is written before the exit");
  CHECK(!std::filesystem::exists(fixture.output));
  fixture.Exit();
  const auto lines = FileLines(fixture.output);
  UNSCOPED_INFO("a launch is each clEnqueueNDRangeKernel, whatever it returned");
  CHECK((lines.size() == 4 && lines[0] == "Launch#,Time[sec]" && lines[1].rfind("1,", 0) == 0 &&
         lines[2].rfind("2,", 0) == 0 && lines[3].rfind("3,", 0) == 0));

  std::filesystem::remove(fixture.output);
  fixture.Exit();
  UNSCOPED_INFO("the results are written once");
  CHECK(!std::filesystem::exists(fixture.output));
}

TEST_CASE("OpenCL benchmark passes launch keys to the service", "[OpenCL][benchmark]") {
  Fixture fixture("keys");
  fixture.Enqueue(CL_SUCCESS, 7);
  fixture.Enqueue(CL_SUCCESS, 4);
  fixture.Exit();
  const auto lines = FileLines(fixture.output);
  UNSCOPED_INFO("the layer gives the service the command keys");
  CHECK((lines.size() == 3 && lines[1].rfind("1,", 0) == 0 && lines[2] == "2,0"));
}

// A plugin closes the recorder before the application exits; the stream holds the launches up
// to the close.
TEST_CASE("OpenCL benchmark stops counting at recorder close", "[OpenCL][benchmark]") {
  {
    Fixture fixture("close_stream", true, true);
    fixture.Enqueue(CL_SUCCESS, 1);
    fixture.Enqueue(CL_SUCCESS, 2);
    fixture.Publish(PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER);
    fixture.Enqueue(CL_SUCCESS, 3);
    UNSCOPED_INFO("nothing is written before the stream is saved");
    CHECK(!std::filesystem::exists(fixture.output));
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_STREAM_SAVED);
    fixture.Enqueue(CL_SUCCESS, 4);
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT);
    UNSCOPED_INFO("the launches after the close of the recorder are left out");
    CHECK(FileLines(fixture.output).size() == 3);
  }
  {
    Fixture fixture("close_no_stream", true, false);
    fixture.Enqueue(CL_SUCCESS, 1);
    fixture.Publish(PUBLISHER_PLUGIN, TOPIC_CLOSE_RECORDER);
    fixture.Enqueue(CL_SUCCESS, 2);
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT);
    UNSCOPED_INFO("without a stream the results are written when the recorder closes");
    CHECK(FileLines(fixture.output).size() == 2);
  }
  {
    Fixture fixture("exit_no_stream", true, false);
    fixture.Enqueue(CL_SUCCESS, 1);
    fixture.Publish(PUBLISHER_RECORDER, TOPIC_PROGRAM_EXIT);
    UNSCOPED_INFO("without a stream or a close the results are written at the exit");
    CHECK(FileLines(fixture.output).size() == 2);
  }
}

TEST_CASE("OpenCL benchmark shares output with frame benchmarks", "[OpenCL][benchmark]") {
  Fixture fixture("shared");
  const std::filesystem::path launches = TempPath("shared_OpenCL.csv");
  BenchmarkWriter frames("OpenGL", BenchmarkWriter::Table::Frames, fixture.output.string(),
                         fixture.bus);
  fixture.Enqueue(CL_SUCCESS);
  fixture.Exit();
  UNSCOPED_INFO("the launches go next to the file of the frames of another API");
  CHECK((FileLines(launches).size() == 2 && !std::filesystem::exists(fixture.output)));
}

} // namespace
} // namespace gits::opencl
