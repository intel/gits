// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "arguments.h"

#include <typeindex>

// The Windows handles that Level Zero imports from other APIs, such as Vulkan, which a stream
// holds as the keys of the commands that exported them (see externalHandleService.h).

namespace gits::levelzero {

// Gives `arg` the key of the command that exported its handle, which precedes the command
// `command` with the key `commandKey` that imports it. Refuses a handle that no recorded command
// exported, and an object the application named, which a replay could not import.
void UpdateExportKey(ExternalHandleArgument& arg, const char* command, GITSKey commandKey);

class ExportKeyVisitor : public HandleVisitor {
public:
  ExportKeyVisitor(const char* command, GITSKey commandKey)
      : m_Command(command), m_CommandKey(commandKey) {}

  void Visit(std::type_index /*type*/, const void* /*handle*/, GITSKey& /*key*/) override {}

  void Visit(ExternalHandleArgument& arg) override {
    UpdateExportKey(arg, m_Command, m_CommandKey);
  }

private:
  const char* m_Command;
  GITSKey m_CommandKey;
};

// UpdateExportKey for each Windows handle `arg` holds, in structures, arrays and chains. The
// wrappers call it once the import succeeded: a failed one is replayed without a handle.
template <typename ArgumentT>
void UpdateExportKeys(const char* command, ArgumentT& arg, GITSKey commandKey) {
  ExportKeyVisitor visitor(command, commandKey);
  VisitHandles(visitor, arg);
}

} // namespace gits::levelzero
