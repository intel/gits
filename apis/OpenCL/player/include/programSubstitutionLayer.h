// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"
#include "programFiles.h"

#include <cstdint>
#include <filesystem>
#include <map>
#include <string>
#include <unordered_map>

namespace gits::opencl {

// OpenCL.Player.ProgramSubstitution: gives the driver, in the place of what the stream holds,
// the file of `directory` with the name programFiles.h gives what each program is created
// from, as the DumpPrograms plugin writes them, and logs each file it gives. The player stops
// with an error if a file is missing or empty, if a command fails to create a program from
// the files it got and created it when the stream was recorded, and likewise for the build or
// compilation of such a program; the player logs the build log before. The stream, and a
// subcapture of it, keep what the stream holds. The layer runs after the other layers, which
// thus see what the stream holds before the driver is called.
class ProgramSubstitutionLayer : public Layer {
public:
  // Stops if `directory` is not a directory.
  explicit ProgramSubstitutionLayer(std::filesystem::path directory);

  void Pre(clCreateProgramWithSourceCommand& command) override;
  void Post(clCreateProgramWithSourceCommand& command) override;
  void Pre(clCreateProgramWithILCommand& command) override;
  void Post(clCreateProgramWithILCommand& command) override;
  void Pre(clCreateProgramWithILKHRCommand& command) override;
  void Post(clCreateProgramWithILKHRCommand& command) override;
  void Pre(clCreateProgramWithBinaryCommand& command) override;
  void Post(clCreateProgramWithBinaryCommand& command) override;
  void Pre(clBuildProgramCommand& command) override;
  void Post(clBuildProgramCommand& command) override;
  void Pre(clCompileProgramCommand& command) override;
  void Post(clCompileProgramCommand& command) override;

private:
  // Gives clCreateProgramWithIL or clCreateProgramWithILKHR the file of its program.
  template <typename CommandT>
  void SubstituteIl(CommandT& command);
  // The bytes of the file of `file` for the program `program` of `command`.
  std::vector<uint8_t> Read(const Command& command, GITSKey program, const ProgramFile& file);
  // Remembers the error code of the recording of `command`, which uses the program `program`,
  // if the files of the program were substituted.
  void Remember(const Command& command, GITSKey program);
  // Stops if `command` failed in the replay and not when it was recorded.
  void Check(const Command& command, GITSKey program);

  const std::filesystem::path m_Directory;
  // The files given in the place of what the stream holds, by program.
  std::map<GITSKey, std::string> m_Substituted;
  // The error codes of the recording of the commands between their Pre and their Post, by key.
  std::unordered_map<uint64_t, cl_int> m_Recorded;
};

} // namespace gits::opencl
