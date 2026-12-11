// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "programFiles.h"

#include <xxhash.h>

#include <cstdio>
#include <fstream>
#include <iterator>

namespace gits::opencl {

std::string ProgramFile::Name(GITSKey program) const {
  char hash[17];
  std::snprintf(hash, sizeof(hash), "%016llx",
                static_cast<unsigned long long>(XXH3_64bits(Bytes.data(), Bytes.size())));
  std::string name = "O" + std::to_string(program) + "_";
  if (Index) {
    name += std::to_string(*Index) + "_";
  }
  return name + hash + Extension;
}

std::vector<ProgramFile> ProgramFiles(const clCreateProgramWithSourceCommand& command) {
  if (!command.m_strings.HasValue) {
    return {};
  }
  ProgramFile file{{}, ".cl"};
  for (const ArrayArgument<char>& string : command.m_strings.Value) {
    file.Bytes.insert(file.Bytes.end(), string.Data.begin(), string.Data.end());
  }
  return {std::move(file)};
}

namespace {

std::vector<ProgramFile> IlFiles(const ArrayArgument<uint8_t>& il) {
  if (!il.HasValue) {
    return {};
  }
  return {{il.Data, ".spv"}};
}

} // namespace

std::vector<ProgramFile> ProgramFiles(const clCreateProgramWithILCommand& command) {
  return IlFiles(command.m_il);
}

std::vector<ProgramFile> ProgramFiles(const clCreateProgramWithILKHRCommand& command) {
  return IlFiles(command.m_il);
}

std::vector<ProgramFile> ProgramFiles(const clCreateProgramWithBinaryCommand& command) {
  const ProgramBinariesArgument& binaries = command.m_binaries;
  std::vector<ProgramFile> files;
  if (!binaries.HasValue) {
    return files;
  }
  for (size_t i = 0; i < binaries.Value.size(); ++i) {
    if (i < binaries.Replaced.size() && binaries.Replaced[i]) {
      continue;
    }
    files.push_back({binaries.Value[i].Data, ".bin", i});
  }
  return files;
}

std::optional<std::vector<uint8_t>> ReadProgramFile(const std::filesystem::path& path) {
  std::ifstream file(path, std::ios::binary);
  if (!file) {
    return std::nullopt;
  }
  std::vector<uint8_t> bytes((std::istreambuf_iterator<char>(file)),
                             std::istreambuf_iterator<char>());
  if (file.bad()) {
    return std::nullopt;
  }
  return bytes;
}

} // namespace gits::opencl
