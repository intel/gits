// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "programSubstitutionLayer.h"

#include "log.h"

#include <stdexcept>

namespace gits::opencl {

namespace {

const char* const OPTION = "OpenCL.Player.ProgramSubstitution: ";

} // namespace

ProgramSubstitutionLayer::ProgramSubstitutionLayer(std::filesystem::path directory)
    : Layer("ProgramSubstitution"), m_Directory(std::move(directory)) {
  std::error_code error;
  if (!std::filesystem::is_directory(m_Directory, error)) {
    throw std::runtime_error(std::string(OPTION) + "the directory '" + m_Directory.string() +
                             "' does not exist. Set Directory to the files the DumpPrograms "
                             "plugin wrote, edited where the replay is to differ.");
  }
  LOG_INFO << OPTION << "the programs are created from the files of " << m_Directory.string();
}

std::vector<uint8_t> ProgramSubstitutionLayer::Read(const Command& command,
                                                    GITSKey program,
                                                    const ProgramFile& file) {
  const std::filesystem::path path = m_Directory / file.Name(program);
  std::optional<std::vector<uint8_t>> bytes = ReadProgramFile(path);
  if (!bytes) {
    throw std::runtime_error(std::string(OPTION) + "the file '" + path.string() + "' of " +
                             command.GetName() + " (command " + std::to_string(command.m_Key) +
                             ") is missing. The DumpPrograms plugin writes a file for each "
                             "program of the stream.");
  }
  if (bytes->empty()) {
    throw std::runtime_error(std::string(OPTION) + "the file '" + path.string() + "' of " +
                             command.GetName() + " (command " + std::to_string(command.m_Key) +
                             ") is empty.");
  }
  LOG_INFO << OPTION << command.GetName() << " (command " << command.m_Key << ") creates O"
           << program << " from " << path.string()
           << (*bytes == file.Bytes ? ", which the stream holds" : ", which was edited");
  std::string& files = m_Substituted[program];
  files += (files.empty() ? "" : ", ") + path.string();
  return std::move(*bytes);
}

void ProgramSubstitutionLayer::Pre(clCreateProgramWithSourceCommand& command) {
  const std::vector<ProgramFile> files = ProgramFiles(command);
  if (files.empty() || command.m_Return.Key == 0) {
    return;
  }
  const std::vector<uint8_t> bytes = Read(command, command.m_Return.Key, files[0]);
  ArrayArgument<char> source;
  source.HasValue = true;
  source.Data.assign(bytes.begin(), bytes.end());
  command.m_strings.Value.assign(1, std::move(source));
  command.m_count.Value = 1;
  Remember(command, command.m_Return.Key);
}

void ProgramSubstitutionLayer::Post(clCreateProgramWithSourceCommand& command) {
  Check(command, command.m_Return.Key);
}

template <typename CommandT>
void ProgramSubstitutionLayer::SubstituteIl(CommandT& command) {
  const std::vector<ProgramFile> files = ProgramFiles(command);
  if (files.empty() || command.m_Return.Key == 0) {
    return;
  }
  command.m_il.Data = Read(command, command.m_Return.Key, files[0]);
  command.m_length.Value = command.m_il.Data.size();
  Remember(command, command.m_Return.Key);
}

void ProgramSubstitutionLayer::Pre(clCreateProgramWithILCommand& command) {
  SubstituteIl(command);
}

void ProgramSubstitutionLayer::Post(clCreateProgramWithILCommand& command) {
  Check(command, command.m_Return.Key);
}

void ProgramSubstitutionLayer::Pre(clCreateProgramWithILKHRCommand& command) {
  SubstituteIl(command);
}

void ProgramSubstitutionLayer::Post(clCreateProgramWithILKHRCommand& command) {
  Check(command, command.m_Return.Key);
}

void ProgramSubstitutionLayer::Pre(clCreateProgramWithBinaryCommand& command) {
  const std::vector<ProgramFile> files = ProgramFiles(command);
  if (files.empty() || command.m_Return.Key == 0) {
    return;
  }
  for (const ProgramFile& file : files) {
    command.m_binaries.Value[*file.Index].Data = Read(command, command.m_Return.Key, file);
  }
  Remember(command, command.m_Return.Key);
}

void ProgramSubstitutionLayer::Post(clCreateProgramWithBinaryCommand& command) {
  Check(command, command.m_Return.Key);
}

void ProgramSubstitutionLayer::Pre(clBuildProgramCommand& command) {
  Remember(command, command.m_program.Key);
}

void ProgramSubstitutionLayer::Post(clBuildProgramCommand& command) {
  Check(command, command.m_program.Key);
}

void ProgramSubstitutionLayer::Pre(clCompileProgramCommand& command) {
  Remember(command, command.m_program.Key);
}

void ProgramSubstitutionLayer::Post(clCompileProgramCommand& command) {
  Check(command, command.m_program.Key);
}

void ProgramSubstitutionLayer::Remember(const Command& command, GITSKey program) {
  if (!m_Substituted.contains(program)) {
    return;
  }
  if (const std::optional<cl_int> recorded = command.GetErrorCode()) {
    m_Recorded[command.m_Key] = *recorded;
  }
}

void ProgramSubstitutionLayer::Check(const Command& command, GITSKey program) {
  const auto it = m_Recorded.find(command.m_Key);
  if (it == m_Recorded.end()) {
    return;
  }
  const cl_int recorded = it->second;
  m_Recorded.erase(it);
  const std::optional<cl_int> replayed = command.GetErrorCode();
  if (!replayed || *replayed == CL_SUCCESS || recorded != CL_SUCCESS) {
    return;
  }
  throw std::runtime_error(std::string(OPTION) + command.GetName() + " (command " +
                           std::to_string(command.m_Key) + ") failed with " +
                           std::to_string(*replayed) + " for O" + std::to_string(program) +
                           ", which is created from " + m_Substituted[program] +
                           "; it succeeded when the stream was recorded. Correct the file.");
}

} // namespace gits::opencl
