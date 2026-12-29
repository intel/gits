// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "programSubstitutionLayer.h"

#include <catch2/catch_test_macros.hpp>

#include <filesystem>
#include <fstream>
#include <stdexcept>
#include <string>
#include <vector>

// Checks the names of the files of programs, what the layer gives the driver in the place of
// what the stream holds, and when it stops. It needs no OpenCL driver.

namespace gits::opencl {
namespace {

std::filesystem::path g_Dir;

void WriteFile(const std::string& name, const std::string& text) {
  std::ofstream(g_Dir / name, std::ios::binary) << text;
}

std::vector<uint8_t> Bytes(const std::string& text) {
  return {text.begin(), text.end()};
}

std::string Text(const ArrayArgument<char>& string) {
  return {string.Data.begin(), string.Data.end()};
}

// A clCreateProgramWithSource that created the program `program`.
clCreateProgramWithSourceCommand Source(GITSKey program, std::vector<const char*> strings) {
  clCreateProgramWithSourceCommand command(1, nullptr, static_cast<cl_uint>(strings.size()),
                                           strings.data(), nullptr);
  command.m_Key = program + 100;
  command.m_Return.Key = program;
  const cl_int success = CL_SUCCESS;
  command.m_errcode_ret = ArrayArgument<cl_int>(&success, 1);
  return command;
}

void TestNames() {
  clCreateProgramWithSourceCommand command = Source(3, {"kernel void a", "(){}"});
  const std::vector<ProgramFile> files = ProgramFiles(command);
  UNSCOPED_INFO("a source is one file of its strings joined");
  REQUIRE(files.size() == 1);
  CHECK(files[0].Bytes == Bytes("kernel void a(){}"));
  UNSCOPED_INFO("the name has the program and the hash of the source");
  CHECK((files[0].Name(3) == "O3_" + files[0].Name(3).substr(3, 16) + ".cl" &&
         files[0].Name(3).size() == 3 + 16 + 3));
  UNSCOPED_INFO("the name stays the same for the same source");
  CHECK(ProgramFiles(Source(3, {"kernel void a(){}"}))[0].Name(3) == files[0].Name(3));
  UNSCOPED_INFO("another source has another name");
  CHECK(ProgramFiles(Source(3, {"kernel void b(){}"}))[0].Name(3) != files[0].Name(3));

  const uint8_t il[] = {3, 2, 0x23, 7};
  clCreateProgramWithILCommand ilCommand(1, nullptr, il, sizeof(il));
  UNSCOPED_INFO("an intermediate language is a .spv file");
  CHECK(ProgramFiles(ilCommand)[0].Name(4).ends_with(".spv"));

  const uint8_t first[] = {1, 2};
  const uint8_t second[] = {3};
  const unsigned char* binaries[] = {first, second};
  const size_t lengths[] = {sizeof(first), sizeof(second)};
  clCreateProgramWithBinaryCommand binary(1, nullptr, 2, nullptr, lengths, binaries);
  const std::vector<ProgramFile> binaryFiles = ProgramFiles(binary);
  UNSCOPED_INFO("a binary is a file per device with its place in the name");
  CHECK((binaryFiles.size() == 2 && binaryFiles[1].Name(5).starts_with("O5_1_") &&
         binaryFiles[1].Name(5).ends_with(".bin")));
  binary.m_binaries.Replaced = {false, true};
  UNSCOPED_INFO("a binary the replay built for a program of the stream has no file");
  CHECK(ProgramFiles(binary).size() == 1);
}

void TestSource() {
  ProgramSubstitutionLayer layer(g_Dir);
  clCreateProgramWithSourceCommand command = Source(3, {"kernel void a", "(){}"});
  WriteFile(ProgramFiles(command)[0].Name(3), "kernel void edited(){}");
  layer.Pre(command);
  UNSCOPED_INFO("the source is the file, as one string");
  CHECK((command.m_count.Value == 1 && command.m_strings.Value.size() == 1 &&
         Text(command.m_strings.Value[0]) == "kernel void edited(){}"));
  layer.Post(command);

  clBuildProgramCommand build;
  build.m_Key = 200;
  build.m_program.Key = 3;
  build.m_Return.Value = CL_SUCCESS;
  layer.Pre(build);
  build.m_Return.Value = CL_BUILD_PROGRAM_FAILURE;
  UNSCOPED_INFO("a build of a program from files that fails stops the player");
  CHECK_THROWS_AS(layer.Post(build), std::runtime_error);

  clBuildProgramCommand other;
  other.m_Key = 201;
  other.m_program.Key = 9;
  other.m_Return.Value = CL_SUCCESS;
  layer.Pre(other);
  other.m_Return.Value = CL_BUILD_PROGRAM_FAILURE;
  UNSCOPED_INFO("a build of a program of the stream that fails does not stop the player");
  CHECK_NOTHROW(layer.Post(other));
}

void TestStops() {
  UNSCOPED_INFO("a directory that does not exist stops the player");
  CHECK_THROWS_AS(ProgramSubstitutionLayer(g_Dir / "missing"), std::runtime_error);

  ProgramSubstitutionLayer layer(g_Dir);
  clCreateProgramWithSourceCommand missing = Source(4, {"kernel void missing(){}"});
  UNSCOPED_INFO("a missing file stops the player");
  CHECK_THROWS_AS(layer.Pre(missing), std::runtime_error);

  clCreateProgramWithSourceCommand empty = Source(5, {"kernel void empty(){}"});
  WriteFile(ProgramFiles(empty)[0].Name(5), "");
  UNSCOPED_INFO("an empty file stops the player");
  CHECK_THROWS_AS(layer.Pre(empty), std::runtime_error);

  clCreateProgramWithSourceCommand invalid = Source(6, {"kernel void invalid(){}"});
  WriteFile(ProgramFiles(invalid)[0].Name(6), "not a kernel");
  layer.Pre(invalid);
  invalid.m_errcode_ret.Data[0] = CL_INVALID_VALUE;
  UNSCOPED_INFO("a program that cannot be created from its file stops the player");
  CHECK_THROWS_AS(layer.Post(invalid), std::runtime_error);
}

void TestIlAndBinaries() {
  ProgramSubstitutionLayer layer(g_Dir);
  const uint8_t il[] = {3, 2, 0x23, 7};
  clCreateProgramWithILCommand ilCommand(1, nullptr, il, sizeof(il));
  ilCommand.m_Return.Key = 7;
  WriteFile(ProgramFiles(ilCommand)[0].Name(7), "edited il");
  layer.Pre(ilCommand);
  UNSCOPED_INFO("the intermediate language is the file, with its length");
  CHECK((ilCommand.m_il.Data == Bytes("edited il") && ilCommand.m_length.Value == 9));

  const uint8_t first[] = {1, 2};
  const uint8_t second[] = {3};
  const unsigned char* binaries[] = {first, second};
  const size_t lengths[] = {sizeof(first), sizeof(second)};
  clCreateProgramWithBinaryCommand binary(1, nullptr, 2, nullptr, lengths, binaries);
  binary.m_Return.Key = 8;
  binary.m_binaries.Replaced = {false, true};
  WriteFile(ProgramFiles(binary)[0].Name(8), "edited binary");
  layer.Pre(binary);
  UNSCOPED_INFO("each binary is its file, except one the replay built");
  CHECK((binary.m_binaries.Value[0].Data == Bytes("edited binary") &&
         binary.m_binaries.Value[1].Data == std::vector<uint8_t>{3}));
}

TEST_CASE("OpenCL program substitution layer: program files",
          "[OpenCL][programSubstitutionLayer]") {
  g_Dir = std::filesystem::temp_directory_path() / "gits_program_substitution_test";
  std::error_code error;
  std::filesystem::remove_all(g_Dir, error);
  std::filesystem::create_directories(g_Dir, error);
  SECTION("names") {
    TestNames();
  }
  SECTION("source") {
    TestSource();
  }
  SECTION("stops") {
    TestStops();
  }
  SECTION("IL and binaries") {
    TestIlAndBinaries();
  }
  std::filesystem::remove_all(g_Dir, error);
}

} // namespace
} // namespace gits::opencl
