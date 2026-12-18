// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================
${AUTO_GENERATED_HEADER}

// The commands enabled for capture, numbered from 0 in the order of their names (see
// codegen/generator_layer_interface.py), for a layer that keeps something for each command
// in an array. Unlike the identifiers of commandIdsAuto.h, the numbers change whenever a
// command is enabled, and are never written to a stream.

#pragma once

#include "commandIdsAuto.h"

#include <array>
#include <cstddef>

namespace gits::opencl {

// Number of commands enabled for capture.
inline constexpr std::size_t COMMAND_INDEX_COUNT = ${len(commands)};

// Index of the command `id`, in [0, COMMAND_INDEX_COUNT), or COMMAND_INDEX_COUNT for a
// command that is not enabled for capture or that GITS adds itself (commandsCustom.h).
constexpr std::size_t CommandIndex(CommandId id) {
  switch (id) {
% for index, cmd in enumerate(commands):
  case CommandId::${command_id_name(cmd)}:
    return ${index};
% endfor
  default:
    return COMMAND_INDEX_COUNT;
  }
}

// Name of the command of each index, as Command::GetName gives it.
inline constexpr std::array<const char*, COMMAND_INDEX_COUNT> COMMAND_NAMES = {
% for cmd in commands:
    "${cmd.name}",
% endfor
};

} // namespace gits::opencl
