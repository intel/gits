// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "layerAuto.h"

#include <cstdint>
#include <string>

namespace gits::opencl {

struct BuildOptionsConfig {
  // Options removed from the recorded ones, separated by spaces. An option with a separate
  // value, such as "-D NAME", is one option, the same as "-DNAME"; one that ends with '*'
  // removes every option that begins with the text before it.
  std::string Remove;
  // Options added after the recorded ones.
  std::string Append;
  // Whether Append takes the place of the recorded options.
  bool Replace{false};
  // Which of clBuildProgram, clCompileProgram and clLinkProgram get the options.
  bool Build{true};
  bool Compile{true};
  bool Link{true};
};

// The options of a build, compilation or link with `config` applied. The first
// `keptIncludeDirectories` options -I of `recorded`, whose headers the stream holds, are never
// removed and stay in their order, so that the player finds the headers of each.
std::string ApplyBuildOptions(const std::string& recorded,
                              const BuildOptionsConfig& config,
                              size_t keptIncludeDirectories);

// Changes the options of clBuildProgram, clCompileProgram and clLinkProgram in the player
// before the driver gets them, and logs each change. The stream keeps the recorded options: a
// subcapture holds those.
class BuildOptionsLayer : public Layer {
public:
  explicit BuildOptionsLayer(const BuildOptionsConfig& config);

  void Pre(clBuildProgramCommand& command) override;
  void Pre(clCompileProgramCommand& command) override;
  void Pre(clLinkProgramCommand& command) override;

private:
  void Apply(const Command& command, ArrayArgument<char>& options, size_t keptIncludeDirectories);

  const BuildOptionsConfig m_Config;
};

} // namespace gits::opencl
