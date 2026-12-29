// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#include "commandIdMapService.h"

#include <stdexcept>
#include <string>

namespace gits::levelzero {

CommandIdMapService& CommandIdMapService::Get() {
  static CommandIdMapService instance;
  return instance;
}

void CommandIdMapService::Add(GITSKey commandList, uint64_t recorded, uint64_t replay) {
  m_Ids[{commandList, recorded}] = replay;
}

void CommandIdMapService::Clone(GITSKey commandList, GITSKey clone) {
  for (auto it = m_Ids.lower_bound({commandList, 0});
       it != m_Ids.end() && it->first.first == commandList; ++it) {
    Add(clone, it->first.second, it->second);
  }
}

uint64_t CommandIdMapService::Translate(GITSKey commandList, uint64_t recorded) const {
  const auto it = m_Ids.find({commandList, recorded});
  if (it == m_Ids.end()) {
    throw std::runtime_error("Level Zero stream: the command list " + std::to_string(commandList) +
                             " has no mutable command with the identifier " +
                             std::to_string(recorded) + ".");
  }
  return it->second;
}

void CommandIdMapService::Remove(GITSKey commandList) {
  m_Ids.erase(m_Ids.lower_bound({commandList, 0}), m_Ids.upper_bound({commandList, UINT64_MAX}));
}

void MapCommandId(const HandleArgument<ze_command_list_handle_t>& commandList,
                  const ArrayArgument<uint64_t>& recorded,
                  const uint64_t* replay) {
  if (recorded.Data.empty() || replay == nullptr) {
    return;
  }
  CommandIdMapService::Get().Add(commandList.Key, recorded.Data[0], *replay);
}

void CloneCommandIds(const HandleArgument<ze_command_list_handle_t>& commandList,
                     const HandleArrayArgument<ze_command_list_handle_t>& clone) {
  if (clone.Key.empty() || clone.Key[0] == 0 || clone.Value.empty() || clone.Value[0] == nullptr) {
    return;
  }
  CommandIdMapService::Get().Clone(commandList.Key, clone.Key[0]);
}

void UnmapCommandIds(const HandleArgument<ze_command_list_handle_t>& commandList) {
  CommandIdMapService::Get().Remove(commandList.Key);
}

} // namespace gits::levelzero
