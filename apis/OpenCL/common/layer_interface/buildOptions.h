// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include <algorithm>
#include <cwctype>
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace gits::opencl {

// A directory that the options of a program build or compilation name with -I, in which the
// driver looks for headers. The path follows -I with or without spaces between them and is in
// quotes if it has a space. Begin and End delimit it in the options, quotes included; Path is
// the path without them.
struct IncludeDirectoryOption {
  size_t Begin{};
  size_t End{};
  std::string Path{};
};

// The directories that `options` name with -I, in their order. An -I in quotes, such as in the
// value of a -D option, is text of another option; a quote after a backslash is a character of
// its option and starts or ends no quotes.
inline std::vector<IncludeDirectoryOption> FindIncludeDirectories(const char* options) {
  std::vector<IncludeDirectoryOption> directories;
  if (options == nullptr) {
    return directories;
  }
  const std::string text(options);
  const auto isSpace = [](char c) { return c == ' ' || c == '\t'; };
  bool quoted = false;
  bool startsOption = true;
  size_t position = 0;
  while (position < text.size()) {
    if (!startsOption || text.compare(position, 2, "-I") != 0) {
      if (text.compare(position, 2, "\\\"") == 0) {
        position += 2;
        startsOption = false;
        continue;
      }
      quoted = quoted != (text[position] == '"');
      startsOption = !quoted && isSpace(text[position]);
      ++position;
      continue;
    }
    size_t begin = position + 2;
    while (begin < text.size() && isSpace(text[begin])) {
      ++begin;
    }
    if (begin == text.size()) {
      break;
    }
    IncludeDirectoryOption directory;
    directory.Begin = begin;
    if (text[begin] == '"') {
      const size_t quote = text.find('"', begin + 1);
      const size_t pathEnd = quote == std::string::npos ? text.size() : quote;
      directory.End = quote == std::string::npos ? text.size() : quote + 1;
      directory.Path = text.substr(begin + 1, pathEnd - begin - 1);
    } else {
      size_t end = begin;
      while (end < text.size() && !isSpace(text[end])) {
        ++end;
      }
      directory.End = end;
      directory.Path = text.substr(begin, end - begin);
    }
    position = directory.End;
    startsOption = false;
    directories.push_back(std::move(directory));
  }
  return directories;
}

// `options` with the paths of the directories they name with -I replaced: the nth of them by
// the nth element of `paths` that has a value. A path with a space is put in quotes.
inline std::string ReplaceIncludeDirectories(const char* options,
                                             const std::vector<std::optional<std::string>>& paths) {
  if (options == nullptr) {
    return {};
  }
  const std::string text(options);
  const std::vector<IncludeDirectoryOption> directories = FindIncludeDirectories(options);
  std::string replaced;
  size_t copied = 0;
  for (size_t i = 0; i < directories.size() && i < paths.size(); ++i) {
    if (!paths[i].has_value()) {
      continue;
    }
    const std::string& path = *paths[i];
    const bool quoted = path.find_first_of(" \t") != std::string::npos;
    replaced += text.substr(copied, directories[i].Begin - copied);
    replaced += quoted ? '"' + path + '"' : path;
    copied = directories[i].End;
  }
  replaced += text.substr(copied);
  return replaced;
}

// Where the player writes an include directory: the group of directories it writes to one
// directory, and the path of this one from there, with '/' between the names, "." if the two
// are the same.
struct IncludeDirectoryPlace {
  size_t Group{};
  std::string Relative{};
};

// For each of `paths`, the directories the options name with -I, where the player writes it if
// `held` is true, so that a header in one finds those of the others by a relative path, such
// as "../common.h" in a directory in another or "../b/bar.h" in a sibling of b. Paths are made
// lexically normal and their names compared without case, as on Windows. Those that begin
// alike, with the same root or, relative ones, with as many "..", form a group, and each is
// written at its path from the longest beginning all of the group share. A relative path is
// not grouped with an absolute one, as the stream does not say the directory the recording was
// in. Groups are numbered from 0 in the order of their first directories.
inline std::vector<std::optional<IncludeDirectoryPlace>> PlaceIncludeDirectories(
    const std::vector<std::string>& paths, const std::vector<bool>& held) {
  const auto same = [](const std::wstring& a, const std::wstring& b) {
    return std::equal(a.begin(), a.end(), b.begin(), b.end(),
                      [](wchar_t x, wchar_t y) { return std::towlower(x) == std::towlower(y); });
  };
  const auto isHeld = [&](size_t i) { return i < held.size() && held[i]; };
  // The beginning of a path, its root or the ".." it begins with, and the names after it. A
  // lexically normal path has ".." only at its beginning.
  struct Split {
    std::wstring Beginning;
    std::vector<std::wstring> Names;
  };
  std::vector<Split> split;
  for (const std::string& path : paths) {
    const std::filesystem::path normal = std::filesystem::path(path).lexically_normal();
    Split each{normal.root_path().wstring(), {}};
    for (const std::filesystem::path& name : normal.relative_path()) {
      if (name.empty() || name == ".") {
        continue;
      }
      if (name == ".." && each.Names.empty()) {
        each.Beginning += L"../";
      } else {
        each.Names.push_back(name.wstring());
      }
    }
    split.push_back(std::move(each));
  }
  std::vector<size_t> groupOf(paths.size());
  std::vector<size_t> firsts;
  std::vector<size_t> shared;
  for (size_t i = 0; i < paths.size(); ++i) {
    if (!isHeld(i)) {
      continue;
    }
    size_t group = 0;
    while (group < firsts.size() && !same(split[firsts[group]].Beginning, split[i].Beginning)) {
      ++group;
    }
    if (group == firsts.size()) {
      firsts.push_back(i);
      shared.push_back(split[i].Names.size());
    }
    const std::vector<std::wstring>& first = split[firsts[group]].Names;
    size_t common = 0;
    while (common < shared[group] && common < split[i].Names.size() &&
           same(first[common], split[i].Names[common])) {
      ++common;
    }
    shared[group] = common;
    groupOf[i] = group;
  }
  std::vector<std::optional<IncludeDirectoryPlace>> places(paths.size());
  for (size_t i = 0; i < paths.size(); ++i) {
    if (!isHeld(i)) {
      continue;
    }
    std::filesystem::path relative;
    for (size_t n = shared[groupOf[i]]; n < split[i].Names.size(); ++n) {
      relative /= split[i].Names[n];
    }
    places[i] =
        IncludeDirectoryPlace{groupOf[i], relative.empty() ? "." : relative.generic_string()};
  }
  return places;
}

} // namespace gits::opencl
