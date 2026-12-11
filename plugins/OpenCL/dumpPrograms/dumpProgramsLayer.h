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
#include <fstream>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace gits::opencl {

// Writes what each program is created from to a file in `directory`, named as programFiles.h
// says, and appends an entry for each such file and for each build, compilation and link to
// programs.yml there, with the options of the command:
//   - {Kind: Source, Program: O3, Key: 5, File: O3_0123456789abcdef.cl}
//   - {Kind: Build, Program: O3, Key: 7, Command: clBuildProgram, Options: "-cl-std=CL2.0"}
// Key is the key of the command. A file is written once a command created its program, with
// what the stream holds: a layer of the player that changes what the driver gets runs after
// this one.
class DumpProgramsLayer : public Layer {
public:
  explicit DumpProgramsLayer(std::filesystem::path directory);

  void Pre(clCreateProgramWithSourceCommand& command) override;
  void Post(clCreateProgramWithSourceCommand& command) override;
  void Pre(clCreateProgramWithILCommand& command) override;
  void Post(clCreateProgramWithILCommand& command) override;
  void Pre(clCreateProgramWithILKHRCommand& command) override;
  void Post(clCreateProgramWithILKHRCommand& command) override;
  void Pre(clCreateProgramWithBinaryCommand& command) override;
  void Post(clCreateProgramWithBinaryCommand& command) override;
  void Post(clBuildProgramCommand& command) override;
  void Post(clCompileProgramCommand& command) override;
  void Post(clLinkProgramCommand& command) override;

private:
  void Remember(const Command& command, std::vector<ProgramFile> files);
  void Write(const Command& command, GITSKey program, const char* kind);
  void Append(const std::string& entry);

  const std::filesystem::path m_Directory;
  std::mutex m_Mutex;
  // The files of the commands between their Pre and their Post, by the key of the command.
  std::unordered_map<uint64_t, std::vector<ProgramFile>> m_Pending;
  std::ofstream m_Entries;
  bool m_Failed{};
};

} // namespace gits::opencl
