// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "commandIdsAuto.h"
#include "zeTypes.h"

#include <cstdint>
#include <optional>

namespace gits::levelzero {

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

  // The name of the command in the Level Zero API, for a layer that handles all commands
  // alike.
  virtual const char* GetName() const = 0;

  // The result the command returned, for a layer that handles all commands alike; none for
  // a command that returns no ze_result_t.
  virtual std::optional<ze_result_t> GetResult() const {
    return std::nullopt;
  }

private:
  CommandId m_Id{};

public:
  // Position of the command in the stream.
  uint64_t m_Key{};
  // Thread of the application that made the call.
  uint32_t m_ThreadId{};
};

} // namespace gits::levelzero
