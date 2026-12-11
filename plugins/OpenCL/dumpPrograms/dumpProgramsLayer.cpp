// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "dumpProgramsLayer.h"

#include "log.h"

#include <cstdio>
#include <cstring>
#include <system_error>

namespace gits::opencl {

namespace {

std::string Object(GITSKey key) {
  return "O" + std::to_string(key);
}

// `text` in double quotes, as YAML has it.
std::string Quoted(const std::string& text) {
  std::string quoted = "\"";
  for (const char c : text) {
    if (c == '"' || c == '\\') {
      quoted += '\\';
      quoted += c;
    } else if (static_cast<unsigned char>(c) < 0x20) {
      char escaped[7];
      std::snprintf(escaped, sizeof(escaped), "\\x%02x", static_cast<unsigned char>(c));
      quoted += escaped;
    } else {
      quoted += c;
    }
  }
  return quoted + "\"";
}

std::string Text(const ArrayArgument<char>& options) {
  return options.HasValue
             ? std::string(options.Data.data(), strnlen(options.Data.data(), options.Data.size()))
             : std::string();
}

std::string Programs(const HandleArrayArgument<cl_program>& programs) {
  std::string list = "[";
  for (size_t i = 0; i < programs.Key.size(); ++i) {
    list += (i == 0 ? "" : ", ") + Object(programs.Key[i]);
  }
  return list + "]";
}

} // namespace

DumpProgramsLayer::DumpProgramsLayer(std::filesystem::path directory)
    : Layer("DumpProgramsPlugin"), m_Directory(std::move(directory)) {}

void DumpProgramsLayer::Pre(clCreateProgramWithSourceCommand& command) {
  Remember(command, ProgramFiles(command));
}

void DumpProgramsLayer::Post(clCreateProgramWithSourceCommand& command) {
  Write(command, command.m_Return.Key, "Source");
}

void DumpProgramsLayer::Pre(clCreateProgramWithILCommand& command) {
  Remember(command, ProgramFiles(command));
}

void DumpProgramsLayer::Post(clCreateProgramWithILCommand& command) {
  Write(command, command.m_Return.Key, "Il");
}

void DumpProgramsLayer::Pre(clCreateProgramWithILKHRCommand& command) {
  Remember(command, ProgramFiles(command));
}

void DumpProgramsLayer::Post(clCreateProgramWithILKHRCommand& command) {
  Write(command, command.m_Return.Key, "Il");
}

void DumpProgramsLayer::Pre(clCreateProgramWithBinaryCommand& command) {
  Remember(command, ProgramFiles(command));
}

void DumpProgramsLayer::Post(clCreateProgramWithBinaryCommand& command) {
  Write(command, command.m_Return.Key, "Binary");
}

void DumpProgramsLayer::Post(clBuildProgramCommand& command) {
  Append("- {Kind: Build, Program: " + Object(command.m_program.Key) +
         ", Key: " + std::to_string(command.m_Key) + ", Command: " + command.GetName() +
         ", Options: " + Quoted(Text(command.m_options)) + "}");
}

void DumpProgramsLayer::Post(clCompileProgramCommand& command) {
  std::string headers = "[";
  for (size_t i = 0; i < command.m_input_headers.Key.size(); ++i) {
    const auto& names = command.m_header_include_names.Value;
    headers += std::string(i == 0 ? "" : ", ") +
               "{Name: " + Quoted(i < names.size() ? Text(names[i]) : std::string()) +
               ", Program: " + Object(command.m_input_headers.Key[i]) + "}";
  }
  Append("- {Kind: Compile, Program: " + Object(command.m_program.Key) +
         ", Key: " + std::to_string(command.m_Key) + ", Command: " + command.GetName() +
         ", Options: " + Quoted(Text(command.m_options)) + ", Headers: " + headers + "]}");
}

void DumpProgramsLayer::Post(clLinkProgramCommand& command) {
  Append("- {Kind: Link, Program: " + Object(command.m_Return.Key) +
         ", Key: " + std::to_string(command.m_Key) + ", Command: " + command.GetName() +
         ", Options: " + Quoted(Text(command.m_options)) +
         ", Inputs: " + Programs(command.m_input_programs) + "}");
}

void DumpProgramsLayer::Remember(const Command& command, std::vector<ProgramFile> files) {
  const std::lock_guard lock(m_Mutex);
  m_Pending[command.m_Key] = std::move(files);
}

void DumpProgramsLayer::Write(const Command& command, GITSKey program, const char* kind) {
  std::vector<ProgramFile> files;
  {
    const std::lock_guard lock(m_Mutex);
    const auto pending = m_Pending.find(command.m_Key);
    if (pending == m_Pending.end()) {
      return;
    }
    files = std::move(pending->second);
    m_Pending.erase(pending);
  }
  if (program == 0) {
    return;
  }
  for (const ProgramFile& file : files) {
    const std::string name = file.Name(program);
    std::error_code error;
    std::filesystem::create_directories(m_Directory, error);
    std::ofstream stream(m_Directory / name, std::ios::binary | std::ios::trunc);
    stream.write(reinterpret_cast<const char*>(file.Bytes.data()), file.Bytes.size());
    if (!stream) {
      LOG_ERROR << "DumpPrograms - cannot write " << (m_Directory / name).string();
      continue;
    }
    std::string entry = std::string("- {Kind: ") + kind + ", Program: " + Object(program) +
                        ", Key: " + std::to_string(command.m_Key);
    if (file.Index) {
      entry += ", Index: " + std::to_string(*file.Index);
    }
    Append(entry + ", File: " + name + "}");
  }
}

void DumpProgramsLayer::Append(const std::string& entry) {
  const std::lock_guard lock(m_Mutex);
  if (!m_Entries.is_open() && !m_Failed) {
    std::error_code error;
    std::filesystem::create_directories(m_Directory, error);
    m_Entries.open(m_Directory / "programs.yml", std::ios::trunc);
    if (!m_Entries) {
      m_Failed = true;
      LOG_ERROR << "DumpPrograms - cannot write " << (m_Directory / "programs.yml").string();
    }
  }
  if (!m_Failed) {
    m_Entries << entry << '\n';
    m_Entries.flush();
  }
}

} // namespace gits::opencl
