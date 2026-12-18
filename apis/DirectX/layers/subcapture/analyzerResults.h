// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once
#include "arguments.h"
#include "command.h"
#include "hashUtils.h"

#include <string>
#include <unordered_set>
#include <unordered_map>

namespace gits {
namespace DirectX {

class AnalyzerResults {
public:
  AnalyzerResults();

  bool RestoreCommandLists() {
    return !m_CommandListKeys.empty();
  }
  bool RestoreCommandList(ObjectKey commandListKey) {
    return m_CommandListKeys.find(commandListKey) != m_CommandListKeys.end();
  }
  bool RestoreCommandQueueCommand(CommandKey commandKey) {
    return m_CommandQueueCommands.find(commandKey) != m_CommandQueueCommands.end();
  }
  bool RestoreObject(ObjectKey objectKey);
  bool RestoreDescriptor(ObjectKey heapKey, unsigned index);
  bool RestoreTlas(CommandKey buildKey);
  bool RestoreBlas(CommandKey buildKey);
  bool SerializeAccelerationStructure(CommandKey buildKey) const;
  CommandKey GetBlasSourceBuild(CommandKey buildKey);
  bool RestorePrebuildInfo(CommandKey prebuildCommandKey) const;

  static bool IsAnalysis();
  static std::string GetAnalysisFileName();

private:
  bool m_Optimize{};
  std::unordered_set<ObjectKey> m_CommandListKeys;
  std::unordered_set<CommandKey> m_CommandQueueCommands;
  std::unordered_set<ObjectKey> m_ObjectKeys;
  std::unordered_set<std::pair<ObjectKey, unsigned>, UnsignedPairHash> m_Descriptors;
  std::unordered_set<CommandKey> m_Tlases;
  std::unordered_map<CommandKey, CommandKey> m_Blases;
  std::unordered_set<CommandKey> m_PrebuildInfoCommandKeys;
  std::unordered_set<CommandKey> m_SerializedAccelerationStructures;
};

} // namespace DirectX
} // namespace gits
