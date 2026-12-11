// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "dumpProgramsLayer.h"

#include <filesystem>
#include <fstream>
#include <iostream>
#include <sstream>
#include <string>
#include <vector>

// Checks the files and the entries the layer writes, given commands made by the test. It needs
// no OpenCL driver.

namespace gits::opencl {
namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

std::string Contents(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  std::ostringstream text;
  text << file.rdbuf();
  return text.str();
}

std::vector<std::string> Lines(const std::filesystem::path& path) {
  std::ifstream file(path);
  std::vector<std::string> lines;
  for (std::string line; std::getline(file, line);) {
    lines.push_back(line);
  }
  return lines;
}

void TestPrograms(const std::filesystem::path& dir) {
  DumpProgramsLayer layer(dir);
  Layer& base = layer;

  const char* strings[] = {"kernel void a", "(){}"};
  clCreateProgramWithSourceCommand source(1, nullptr, 2, strings, nullptr);
  source.m_Key = 5;
  base.Pre(source);
  source.m_Return.Key = 3;
  base.Post(source);
  const std::string sourceName = ProgramFiles(source)[0].Name(3);
  Check("the source is written with its strings joined",
        Contents(dir / sourceName) == "kernel void a(){}");

  const char* failedStrings[] = {"kernel void failed(){}"};
  clCreateProgramWithSourceCommand failed(1, nullptr, 1, failedStrings, nullptr);
  failed.m_Key = 6;
  base.Pre(failed);
  base.Post(failed);

  clBuildProgramCommand build(1, nullptr, 0, nullptr, "-cl-std=CL2.0 -DNAME=\"a\"", nullptr,
                              nullptr);
  build.m_Key = 7;
  build.m_program.Key = 3;
  base.Pre(build);
  base.Post(build);

  const uint8_t first[] = {1, 2};
  const unsigned char* binaries[] = {first};
  const size_t lengths[] = {sizeof(first)};
  clCreateProgramWithBinaryCommand binary(1, nullptr, 1, nullptr, lengths, binaries);
  binary.m_Key = 8;
  base.Pre(binary);
  binary.m_Return.Key = 4;
  base.Post(binary);
  const std::string binaryName = ProgramFiles(binary)[0].Name(4);
  Check("a binary is written", Contents(dir / binaryName) == std::string("\x01\x02", 2));

  const cl_program inputs[] = {nullptr, nullptr};
  clLinkProgramCommand link(1, nullptr, 0, nullptr, "", 2, inputs, nullptr, nullptr);
  link.m_Key = 9;
  link.m_input_programs.Key = {3, 4};
  link.m_Return.Key = 10;
  base.Pre(link);
  base.Post(link);

  const std::vector<std::string> lines = Lines(dir / "programs.yml");
  Check("an entry for each file and each build and link, and none for a failed creation",
        lines.size() == 4);
  Check("the entry of a source names its file",
        lines.size() > 0 &&
            lines[0] == "- {Kind: Source, Program: O3, Key: 5, File: " + sourceName + "}");
  Check("the entry of a build has its options, quoted",
        lines.size() > 1 && lines[1] == "- {Kind: Build, Program: O3, Key: 7, Command: "
                                        "clBuildProgram, Options: \"-cl-std=CL2.0 "
                                        "-DNAME=\\\"a\\\"\"}");
  Check("the entry of a binary has its place",
        lines.size() > 2 && lines[2] == "- {Kind: Binary, Program: O4, Key: 8, Index: 0, File: " +
                                            binaryName + "}");
  Check("the entry of a link has its inputs",
        lines.size() > 3 && lines[3] == "- {Kind: Link, Program: O10, Key: 9, Command: "
                                        "clLinkProgram, Options: \"\", Inputs: [O3, O4]}");
}

} // namespace
} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  const std::filesystem::path dir =
      std::filesystem::temp_directory_path() / "gits_dump_programs_test";
  std::error_code error;
  std::filesystem::remove_all(dir, error);
  TestPrograms(dir);
  std::filesystem::remove_all(dir, error);
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All checks passed" << std::endl;
  return 0;
}
