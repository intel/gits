// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "programSubstitutionLayer.h"

#include <filesystem>
#include <fstream>
#include <functional>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

// Checks the names of the files of programs, what the layer gives the driver in the place of
// what the stream holds, and when it stops. It needs no OpenCL driver.

namespace gits::opencl {
namespace {

unsigned g_Failures = 0;

void Check(const char* what, bool passed) {
  if (!passed) {
    ++g_Failures;
    std::cout << "FAILED: " << what << std::endl;
  }
}

bool Throws(const std::function<void()>& function) {
  try {
    function();
  } catch (const std::runtime_error&) {
    return true;
  }
  return false;
}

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
  Check("a source is one file of its strings joined",
        files.size() == 1 && files[0].Bytes == Bytes("kernel void a(){}"));
  Check("the name has the program and the hash of the source",
        files[0].Name(3) == "O3_" + files[0].Name(3).substr(3, 16) + ".cl" &&
            files[0].Name(3).size() == 3 + 16 + 3);
  Check("the name stays the same for the same source",
        ProgramFiles(Source(3, {"kernel void a(){}"}))[0].Name(3) == files[0].Name(3));
  Check("another source has another name",
        ProgramFiles(Source(3, {"kernel void b(){}"}))[0].Name(3) != files[0].Name(3));

  const uint8_t il[] = {3, 2, 0x23, 7};
  clCreateProgramWithILCommand ilCommand(1, nullptr, il, sizeof(il));
  Check("an intermediate language is a .spv file",
        ProgramFiles(ilCommand)[0].Name(4).ends_with(".spv"));

  const uint8_t first[] = {1, 2};
  const uint8_t second[] = {3};
  const unsigned char* binaries[] = {first, second};
  const size_t lengths[] = {sizeof(first), sizeof(second)};
  clCreateProgramWithBinaryCommand binary(1, nullptr, 2, nullptr, lengths, binaries);
  const std::vector<ProgramFile> binaryFiles = ProgramFiles(binary);
  Check("a binary is a file per device with its place in the name",
        binaryFiles.size() == 2 && binaryFiles[1].Name(5).starts_with("O5_1_") &&
            binaryFiles[1].Name(5).ends_with(".bin"));
  binary.m_binaries.Replaced = {false, true};
  Check("a binary the replay built for a program of the stream has no file",
        ProgramFiles(binary).size() == 1);
}

void TestSource() {
  ProgramSubstitutionLayer layer(g_Dir);
  clCreateProgramWithSourceCommand command = Source(3, {"kernel void a", "(){}"});
  WriteFile(ProgramFiles(command)[0].Name(3), "kernel void edited(){}");
  layer.Pre(command);
  Check("the source is the file, as one string",
        command.m_count.Value == 1 && command.m_strings.Value.size() == 1 &&
            Text(command.m_strings.Value[0]) == "kernel void edited(){}");
  layer.Post(command);

  clBuildProgramCommand build;
  build.m_Key = 200;
  build.m_program.Key = 3;
  build.m_Return.Value = CL_SUCCESS;
  layer.Pre(build);
  build.m_Return.Value = CL_BUILD_PROGRAM_FAILURE;
  Check("a build of a program from files that fails stops the player",
        Throws([&] { layer.Post(build); }));

  clBuildProgramCommand other;
  other.m_Key = 201;
  other.m_program.Key = 9;
  other.m_Return.Value = CL_SUCCESS;
  layer.Pre(other);
  other.m_Return.Value = CL_BUILD_PROGRAM_FAILURE;
  Check("a build of a program of the stream that fails does not stop the player",
        !Throws([&] { layer.Post(other); }));
}

void TestStops() {
  Check("a directory that does not exist stops the player",
        Throws([] { ProgramSubstitutionLayer layer(g_Dir / "missing"); }));

  ProgramSubstitutionLayer layer(g_Dir);
  clCreateProgramWithSourceCommand missing = Source(4, {"kernel void missing(){}"});
  Check("a missing file stops the player", Throws([&] { layer.Pre(missing); }));

  clCreateProgramWithSourceCommand empty = Source(5, {"kernel void empty(){}"});
  WriteFile(ProgramFiles(empty)[0].Name(5), "");
  Check("an empty file stops the player", Throws([&] { layer.Pre(empty); }));

  clCreateProgramWithSourceCommand invalid = Source(6, {"kernel void invalid(){}"});
  WriteFile(ProgramFiles(invalid)[0].Name(6), "not a kernel");
  layer.Pre(invalid);
  invalid.m_errcode_ret.Data[0] = CL_INVALID_VALUE;
  Check("a program that cannot be created from its file stops the player",
        Throws([&] { layer.Post(invalid); }));
}

void TestIlAndBinaries() {
  ProgramSubstitutionLayer layer(g_Dir);
  const uint8_t il[] = {3, 2, 0x23, 7};
  clCreateProgramWithILCommand ilCommand(1, nullptr, il, sizeof(il));
  ilCommand.m_Return.Key = 7;
  WriteFile(ProgramFiles(ilCommand)[0].Name(7), "edited il");
  layer.Pre(ilCommand);
  Check("the intermediate language is the file, with its length",
        ilCommand.m_il.Data == Bytes("edited il") && ilCommand.m_length.Value == 9);

  const uint8_t first[] = {1, 2};
  const uint8_t second[] = {3};
  const unsigned char* binaries[] = {first, second};
  const size_t lengths[] = {sizeof(first), sizeof(second)};
  clCreateProgramWithBinaryCommand binary(1, nullptr, 2, nullptr, lengths, binaries);
  binary.m_Return.Key = 8;
  binary.m_binaries.Replaced = {false, true};
  WriteFile(ProgramFiles(binary)[0].Name(8), "edited binary");
  layer.Pre(binary);
  Check("each binary is its file, except one the replay built",
        binary.m_binaries.Value[0].Data == Bytes("edited binary") &&
            binary.m_binaries.Value[1].Data == std::vector<uint8_t>{3});
}

} // namespace
} // namespace gits::opencl

int main() {
  using namespace gits::opencl;
  g_Dir = std::filesystem::temp_directory_path() / "gits_program_substitution_test";
  std::error_code error;
  std::filesystem::remove_all(g_Dir, error);
  std::filesystem::create_directories(g_Dir, error);
  TestNames();
  TestSource();
  TestStops();
  TestIlAndBinaries();
  std::filesystem::remove_all(g_Dir, error);
  if (g_Failures != 0) {
    std::cout << g_Failures << " checks failed" << std::endl;
    return 1;
  }
  std::cout << "All program substitution tests passed" << std::endl;
  return 0;
}
