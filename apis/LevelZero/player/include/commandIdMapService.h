// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <cstdint>
#include <map>
#include <utility>

namespace gits::levelzero {

// The identifiers the driver gave the mutable commands of the command lists of a stream
// (zeCommandListGetNextCommandIdExp), with those it gave them in the player. The driver
// numbers the commands of each command list on its own, so an identifier names a command of
// one command list. The player runs the commands of a stream one after another on one
// thread, so the service takes no lock.
class CommandIdMapService {
public:
  static CommandIdMapService& Get();
  CommandIdMapService(const CommandIdMapService&) = delete;
  CommandIdMapService& operator=(const CommandIdMapService&) = delete;

  void Add(GITSKey commandList, uint64_t recorded, uint64_t replay);

  // A clone keeps the identifiers of the original commands, even after the original is reset.
  void Clone(GITSKey commandList, GITSKey clone);

  // Throws for an identifier no command gave a command of the command list.
  uint64_t Translate(GITSKey commandList, uint64_t recorded) const;

  // The command list was reset or destroyed, which ends its commands.
  void Remove(GITSKey commandList);

private:
  CommandIdMapService() = default;
  ~CommandIdMapService() = default;

  std::map<std::pair<GITSKey, uint64_t>, uint64_t> m_Ids;
};

// The identifier `replay` the driver wrote for the command a command adds next to the
// command list `commandList`, of which the stream holds `recorded`.
void MapCommandId(const HandleArgument<ze_command_list_handle_t>& commandList,
                  const ArrayArgument<uint64_t>& recorded,
                  const uint64_t* replay);

void CloneCommandIds(const HandleArgument<ze_command_list_handle_t>& commandList,
                     const HandleArrayArgument<ze_command_list_handle_t>& clone);

void UnmapCommandIds(const HandleArgument<ze_command_list_handle_t>& commandList);

} // namespace gits::levelzero
