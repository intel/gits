// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandsAuto.h"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace gits::opencl {

// The files that hold what the programs of a stream are created from, which the DumpPrograms
// plugin writes and the player reads back with OpenCL.Player.ProgramSubstitution. A file is
// named after the program and a hash of what the stream holds, so that the name stays the same
// in a recording, its replays and its dumps:
// - O<program>_<hash>.cl, the source of clCreateProgramWithSource, its strings joined;
// - O<program>_<hash>.spv, the intermediate language of clCreateProgramWithIL or
//   clCreateProgramWithILKHR;
// - O<program>_<index>_<hash>.bin, the binary of clCreateProgramWithBinary for the device at
//   <index> of its device list.
// <program> is the key of the program in the stream, and <hash> the XXH3 64-bit hash of the
// bytes, in 16 hexadecimal digits.
struct ProgramFile {
  std::vector<uint8_t> Bytes;
  const char* Extension{};
  // For a binary, its place among the binaries of the command.
  std::optional<size_t> Index;

  // The name of the file for the program `program`.
  std::string Name(GITSKey program) const;
};

// The files of what a command creates its program from; a binary the player passes in the place
// of the recorded one, which the replay built for a program of the stream
// (ProgramBinariesArgument::Replaced), has none.
std::vector<ProgramFile> ProgramFiles(const clCreateProgramWithSourceCommand& command);
std::vector<ProgramFile> ProgramFiles(const clCreateProgramWithILCommand& command);
std::vector<ProgramFile> ProgramFiles(const clCreateProgramWithILKHRCommand& command);
std::vector<ProgramFile> ProgramFiles(const clCreateProgramWithBinaryCommand& command);

// The bytes of the file `path`, or nothing if it cannot be read.
std::optional<std::vector<uint8_t>> ReadProgramFile(const std::filesystem::path& path);

} // namespace gits::opencl
