// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "buildOptionsLayer.h"

#include "log.h"

#include <cstring>
#include <string_view>
#include <vector>

namespace gits::opencl {

namespace {

struct Option {
  // As written, with one space before a separate value.
  std::string Text;
  // Without the space before a separate value.
  std::string Key;
  bool IncludeDirectory{false};
};

// The words of `text` between spaces outside quotes. A quote after a backslash is a character
// of its word and starts or ends no quotes, as buildOptions.h reads options.
std::vector<std::string> SplitWords(const std::string& text) {
  std::vector<std::string> words;
  std::string word;
  bool quoted = false;
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '\\' && i + 1 < text.size() && text[i + 1] == '"') {
      word += "\\\"";
      ++i;
      continue;
    }
    if (c == '"') {
      quoted = !quoted;
    } else if (!quoted && (c == ' ' || c == '\t' || c == '\n' || c == '\r')) {
      if (!word.empty()) {
        words.push_back(std::move(word));
        word.clear();
      }
      continue;
    }
    word += c;
  }
  if (!word.empty()) {
    words.push_back(std::move(word));
  }
  return words;
}

// The options of `text`; -D, -I and -x take the next word as their value if it does not
// follow them without a space.
std::vector<Option> SplitOptions(const std::string& text) {
  const std::vector<std::string> words = SplitWords(text);
  std::vector<Option> options;
  for (size_t i = 0; i < words.size(); ++i) {
    Option option{words[i], words[i], words[i].starts_with("-I")};
    if ((words[i] == "-D" || words[i] == "-I" || words[i] == "-x") && i + 1 < words.size()) {
      option.Text += " " + words[i + 1];
      option.Key += words[i + 1];
      ++i;
    }
    options.push_back(std::move(option));
  }
  return options;
}

bool Matches(const std::string& key, const std::vector<Option>& removed) {
  for (const Option& option : removed) {
    if (option.Key.ends_with('*')
            ? key.starts_with(std::string_view(option.Key).substr(0, option.Key.size() - 1))
            : key == option.Key) {
      return true;
    }
  }
  return false;
}

} // namespace

std::string ApplyBuildOptions(const std::string& recorded,
                              const BuildOptionsConfig& config,
                              size_t keptIncludeDirectories) {
  const std::vector<Option> removed = SplitOptions(config.Remove);
  std::vector<std::string> kept;
  bool changed = false;
  size_t includeDirectories = 0;
  for (const Option& option : SplitOptions(recorded)) {
    if (option.IncludeDirectory && includeDirectories++ < keptIncludeDirectories) {
      kept.push_back(option.Text);
    } else if (config.Replace || Matches(option.Key, removed)) {
      changed = true;
    } else {
      kept.push_back(option.Text);
    }
  }
  const std::vector<std::string> appended = SplitWords(config.Append);
  if (!changed && appended.empty()) {
    return recorded;
  }
  kept.insert(kept.end(), appended.begin(), appended.end());
  std::string options;
  for (const std::string& option : kept) {
    options += (options.empty() ? "" : " ") + option;
  }
  return options;
}

BuildOptionsLayer::BuildOptionsLayer(const BuildOptionsConfig& config)
    : Layer("BuildOptionsPlugin"), m_Config(config) {}

void BuildOptionsLayer::Pre(clBuildProgramCommand& command) {
  if (m_Config.Build) {
    Apply(command, command.m_options, command.m_options.Directories.size());
  }
}

void BuildOptionsLayer::Pre(clCompileProgramCommand& command) {
  if (m_Config.Compile) {
    Apply(command, command.m_options, command.m_options.Directories.size());
  }
}

void BuildOptionsLayer::Pre(clLinkProgramCommand& command) {
  if (m_Config.Link) {
    Apply(command, command.m_options, 0);
  }
}

void BuildOptionsLayer::Apply(const Command& command,
                              ArrayArgument<char>& options,
                              size_t keptIncludeDirectories) {
  const std::string recorded =
      options.HasValue && !options.Data.empty()
          ? std::string(options.Data.data(), strnlen(options.Data.data(), options.Data.size()))
          : std::string();
  const std::string replayed = ApplyBuildOptions(recorded, m_Config, keptIncludeDirectories);
  if (replayed == recorded) {
    return;
  }
  LOG_INFO << "BuildOptions - " << command.GetName() << " (command " << command.m_Key
           << "): options \"" << recorded << "\" replaced with \"" << replayed << "\"";
  options.HasValue = true;
  options.Data.assign(replayed.begin(), replayed.end());
  options.Data.push_back('\0');
}

} // namespace gits::opencl
