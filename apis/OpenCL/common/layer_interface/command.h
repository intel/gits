// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandIdsAuto.h"

#include <cstdint>

namespace gits::opencl {

// What every command in a stream has. The generated command classes (commandsAuto.h) derive
// from it and add the arguments of their command.
class Command {
public:
  Command(CommandId id, uint32_t threadId) : m_Id(id), m_ThreadId(threadId) {}
  explicit Command(CommandId id) : m_Id(id) {}
  virtual ~Command() = default;

  CommandId GetId() const {
    return m_Id;
  }

private:
  CommandId m_Id{};

public:
  // Position of the command in the stream.
  uint64_t m_Key{};
  // Thread of the application that made the call.
  uint32_t m_ThreadId{};
};

} // namespace gits::opencl
