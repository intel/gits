// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"
#include "buildOptions.h"
#include "recorderWrappers.h"

#include <algorithm>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <system_error>
#include <vector>

namespace gits::opencl {

// The most files, and bytes in them, that the recorder copies of a directory in which a build
// looks for headers, and the most entries, directories and others included, it looks through.
// A directory with more is most likely one of a system or a toolkit.
inline constexpr size_t MAX_INCLUDE_FILES = 4096;
inline constexpr uintmax_t MAX_INCLUDE_MIB = 64;
inline constexpr uintmax_t MAX_INCLUDE_BYTES = MAX_INCLUDE_MIB * 1024 * 1024;
inline constexpr size_t MAX_INCLUDE_ENTRIES = 4 * MAX_INCLUDE_FILES;

// Copies the files in `path` and in the directories in it, also in those a link leads to, to
// `files`, each by its path through the links. Returns why it could not, or nothing if it
// could.
inline std::string ReadIncludeDirectory(const std::filesystem::path& path,
                                        std::vector<IncludeFile>& files) {
  namespace fs = std::filesystem;
  std::error_code error;
  uintmax_t bytes = 0;
  // The directories an entry is in, where the links lead, from `path` on. A link to one of them
  // gives the files in it endless paths.
  std::vector<fs::path> enclosing{fs::canonical(path, error)};
  if (error) {
    return error.message();
  }
  auto entry = fs::recursive_directory_iterator(
      path, fs::directory_options::follow_directory_symlink, error);
  size_t entries = 0;
  for (; !error && entry != fs::recursive_directory_iterator(); entry.increment(error)) {
    if (++entries > MAX_INCLUDE_ENTRIES) {
      return "it has more than " + std::to_string(MAX_INCLUDE_ENTRIES) +
             " entries, directories included, the most the recorder looks through of an "
             "include directory";
    }
    enclosing.resize(static_cast<size_t>(entry.depth()) + 1);
    const bool isDirectory = entry->is_directory(error);
    if (!error && isDirectory) {
      fs::path directory = fs::canonical(entry->path(), error);
      if (error) {
        break;
      }
      if (std::find(enclosing.begin(), enclosing.end(), directory) != enclosing.end()) {
        return "the link " + entry->path().string() +
               " leads to a directory it is in, which gives the files in it endless paths";
      }
      enclosing.push_back(std::move(directory));
      continue;
    }
    if (error || !entry->is_regular_file(error)) {
      // A link to nothing names no file the compiler could read.
      error.clear();
      continue;
    }
    const uintmax_t size = entry->file_size(error);
    if (error) {
      break;
    }
    bytes += size;
    if (files.size() == MAX_INCLUDE_FILES) {
      return "it has more than " + std::to_string(MAX_INCLUDE_FILES) +
             " files, the most the recorder copies of an include directory";
    }
    if (bytes > MAX_INCLUDE_BYTES) {
      return "its files hold more than " + std::to_string(MAX_INCLUDE_MIB) +
             " MiB, the most the recorder copies of an include directory";
    }
    std::ifstream stream(entry->path(), std::ios::binary);
    IncludeFile& file = files.emplace_back();
    file.Name = entry->path().lexically_relative(path).generic_string();
    file.Data.assign(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
    if (!stream.is_open() || stream.bad()) {
      return "the file " + entry->path().string() + " cannot be read";
    }
  }
  return error ? error.message() : std::string();
}

// Copies to `options` the files in the directories they name with -I, from which the driver
// reads headers during the call. A path to nothing is held as an empty directory, which the
// player passes instead, so that the replay does not read headers of a directory that exists
// at that path then. A path to a file names no files to copy. A path the recorder cannot
// inspect, or a directory whose files it cannot copy, is refused (see RefuseForStream): a
// replay would find its headers only if they existed at the same path. The directories are
// read again at each call and each command holds its own copy, as the headers may change
// between builds.
inline void HoldIncludeDirectories(const char* command, BuildOptionsArgument& options) {
  if (!options.HasValue) {
    return;
  }
  for (const IncludeDirectoryOption& option : FindIncludeDirectories(options.Data.data())) {
    IncludeDirectoryFiles& directory = options.Directories.emplace_back();
    std::error_code error;
    const std::filesystem::path path(option.Path);
    const std::filesystem::file_status status = std::filesystem::status(path, error);
    if (status.type() == std::filesystem::file_type::not_found) {
      directory.HasValue = true;
      continue;
    }
    if (!error && !std::filesystem::is_directory(status)) {
      continue;
    }
    const std::string failure =
        error ? error.message() : ReadIncludeDirectory(path, directory.Files);
    if (failure.empty()) {
      directory.HasValue = true;
      continue;
    }
    directory.Files.clear();
    RefuseForStream(command,
                    std::string(command) + " takes headers from the include directory " +
                        option.Path + ", whose files a stream cannot hold: " + failure + ".",
                    "is given to the trace and plugins as usual");
  }
}

} // namespace gits::opencl
