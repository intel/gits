// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "benchmarkWriter.h"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <memory>
#include <sstream>
#include <string>

// Checks how the benchmark plugins of several APIs in one process share their files, with
// writers of made-up APIs on a message bus of the test's own.

namespace gits {
namespace {

using Table = BenchmarkWriter::Table;

void Check(const char* what, bool passed) {
  INFO(what);
  CHECK(passed);
}

std::filesystem::path g_Dir;

std::string PathOf(const char* name) {
  const std::filesystem::path path = g_Dir / name;
  std::error_code error;
  std::filesystem::remove(path, error);
  return path.string();
}

std::string Contents(const std::string& path) {
  std::ifstream file(path);
  std::ostringstream text;
  text << file.rdbuf();
  return text.str();
}

const std::string FRAMES_OPENGL = "Frame#,Time[sec]\n1,0.5\n2,0.25\n";
const std::string FRAMES_VULKAN = "Frame#,Time[sec]\n1,0.5\n2,0.24\n";
const std::string LAUNCHES = "Launch#,Time[sec]\n1,0.1\n2,0.2\n3,0.3\n";

void TestOneApi() {
  MessageBus bus;
  const std::string path = PathOf("alone.csv");
  BenchmarkWriter opencl("OpenCL", Table::Launches, path, bus);
  Check("launches alone are written to the file as configured",
        opencl.Write(LAUNCHES, 3) == path && Contents(path) == LAUNCHES);

  BenchmarkWriter again("OpenCL", Table::Launches, path, bus);
  Check("a file is overwritten by the next writer of the same API",
        again.Write("x\n", 0) == path && Contents(path) == "x\n");
}

void TestLaunchesWithFrames() {
  for (const bool framesFirst : {true, false}) {
    MessageBus bus;
    const std::string path = PathOf("shared.csv");
    const std::string launchesPath = PathOf("shared_OpenCL.csv");
    std::unique_ptr<BenchmarkWriter> opengl;
    std::unique_ptr<BenchmarkWriter> opencl;
    if (framesFirst) {
      opengl = std::make_unique<BenchmarkWriter>("OpenGL", Table::Frames, path, bus);
      opencl = std::make_unique<BenchmarkWriter>("OpenCL", Table::Launches, path, bus);
    } else {
      opencl = std::make_unique<BenchmarkWriter>("OpenCL", Table::Launches, path, bus);
      opengl = std::make_unique<BenchmarkWriter>("OpenGL", Table::Frames, path, bus);
    }
    const std::string launchesWritten = opencl->Write(LAUNCHES, 3);
    const std::string framesWritten = opengl->Write(FRAMES_OPENGL, 2);
    Check(framesFirst ? "launches go to their own file when a writer of frames was created before"
                      : "launches go to their own file when a writer of frames is created after",
          launchesWritten == launchesPath && Contents(launchesPath) == LAUNCHES);
    Check("the frames keep the file as configured",
          framesWritten == path && Contents(path) == FRAMES_OPENGL);
  }

  MessageBus bus;
  const std::string path = PathOf("launches.csv");
  BenchmarkWriter opengl("OpenGL", Table::Frames, PathOf("frames.csv"), bus);
  BenchmarkWriter opencl("OpenCL", Table::Launches, path, bus);
  Check("launches keep their file when the frames go to another one",
        opencl.Write(LAUNCHES, 3) == path && Contents(path) == LAUNCHES);
}

void TestLaunchesOfTwoApis() {
  MessageBus bus;
  const std::string path = PathOf("two.csv");
  const std::string openclPath = PathOf("two_OpenCL.csv");
  const std::string levelZeroPath = PathOf("two_LevelZero.csv");
  BenchmarkWriter opencl("OpenCL", Table::Launches, path, bus);
  BenchmarkWriter levelZero("LevelZero", Table::Launches, path, bus);
  Check("launches of two APIs go to a file each",
        opencl.Write(LAUNCHES, 3) == openclPath && levelZero.Write("x\n", 0) == levelZeroPath &&
            Contents(openclPath) == LAUNCHES && Contents(levelZeroPath) == "x\n" &&
            !std::filesystem::exists(path));
}

void TestFrames() {
  {
    MessageBus bus;
    const std::string path = PathOf("frames.csv");
    BenchmarkWriter opengl("OpenGL", Table::Frames, path, bus);
    BenchmarkWriter vulkan("Vulkan", Table::Frames, path, bus);
    opengl.Write(FRAMES_OPENGL, 2);
    Check("frames written by another API are not written again",
          vulkan.Write(FRAMES_VULKAN, 2) == path && Contents(path) == FRAMES_OPENGL);
  }
  {
    MessageBus bus;
    const std::string path = PathOf("frames.csv");
    BenchmarkWriter opengl("OpenGL", Table::Frames, path, bus);
    BenchmarkWriter vulkan("Vulkan", Table::Frames, path, bus);
    opengl.Write(FRAMES_OPENGL, 2);
    Check("a writer without frames does not replace frames",
          vulkan.Write("Frame#,Time[sec]\n", 0) == path && Contents(path) == FRAMES_OPENGL);
  }
  {
    MessageBus bus;
    const std::string path = PathOf("frames.csv");
    BenchmarkWriter opengl("OpenGL", Table::Frames, path, bus);
    BenchmarkWriter vulkan("Vulkan", Table::Frames, path, bus);
    vulkan.Write("Frame#,Time[sec]\n", 0);
    Check("frames replace a file written without frames",
          opengl.Write(FRAMES_OPENGL, 2) == path && Contents(path) == FRAMES_OPENGL);
  }
}

void TestNames() {
  MessageBus bus;
  const std::filesystem::path dir = g_Dir / "dump";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  const std::string path = (dir / "bench").string();
  BenchmarkWriter opengl("OpenGL", Table::Frames, path, bus);
  BenchmarkWriter opencl("OpenCL", Table::Launches, path, bus);
  const std::string written = opencl.Write(LAUNCHES, 3);
  Check("a name without an extension gets the API at its end, in a directory that is created",
        written == (dir / "bench_OpenCL").string() && Contents(written) == LAUNCHES);
}

TEST_CASE("Benchmark writers share files across APIs", "[benchmarkWriter]") {
  g_Dir = std::filesystem::temp_directory_path() / "gits_benchmark_writer_test";
  std::error_code error;
  std::filesystem::create_directories(g_Dir, error);
  TestOneApi();
  TestLaunchesWithFrames();
  TestLaunchesOfTwoApis();
  TestFrames();
  TestNames();
  std::filesystem::remove_all(g_Dir, error);
}

} // namespace
} // namespace gits
