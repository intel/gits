// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "clTypes.h"
#include "commandIdsAuto.h"

#include <cstdint>
#include <optional>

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

  // The name of the command in the OpenCL API, for a layer that handles all commands alike.
  virtual const char* GetName() const = 0;

  // The error code the command returned or wrote through errcode_ret, for a layer that
  // handles all commands alike; none for a command that reports none, and where the
  // application passed no pointer for it.
  virtual std::optional<cl_int> GetErrorCode() const {
    return std::nullopt;
  }

private:
  CommandId m_Id{};

public:
  // Position of the command in the stream.
  uint64_t m_Key{};
  // Thread of the application that made the call.
  uint32_t m_ThreadId{};

  // The memory a command that read through a pointer filled, in this process: the player's
  // memory for a replayed read, or the region a replayed map for reading returned. Set only for
  // a blocking read or map that succeeded, and only for the layers that get the command after
  // the driver returned; the memory is gone, or unmapped, afterwards. The recorder leaves it
  // unset: the application's memory is at the address the command holds, or returned.
  const void* m_HostMemory{};
  uint64_t m_HostMemorySize{};
};

} // namespace gits::opencl
