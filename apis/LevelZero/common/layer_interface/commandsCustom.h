// ===================== begin_copyright_notice ============================
//
// Copyright (C) 2023-2026 Intel Corporation
//
// SPDX-License-Identifier: MIT
//
// ===================== end_copyright_notice ==============================

#pragma once

#include "argumentCoders.h"
#include "command.h"
#include "commandSerializer.h"

#include <cstdint>
#include <cstring>
#include <string>
#include <utility>

// The commands of a stream that are written by hand, with their layout in a stream and
// their serializers.

namespace gits::levelzero {

// Lays a command written by hand out for the stream when it is constructed.
template <typename CommandT, CommandId ID>
class CustomCommandSerializer : public stream::CommandSerializer {
public:
  explicit CustomCommandSerializer(const CommandT& command) {
    m_DataSize = GetSize(command);
    m_Data.reset(new char[static_cast<size_t>(m_DataSize)]);
    Encode(command, m_Data.get());
  }

  unsigned Id() const override {
    return static_cast<unsigned>(ID);
  }
};

// Stands in a stream for a call of a command that is not enabled for capture. A stream
// has one for each such call, at the position of the call, and holds the name of the
// command and none of its arguments.
class UnsupportedCommand : public Command {
public:
  UnsupportedCommand() : Command(CommandId::ID_META_UNSUPPORTED_COMMAND) {}
  UnsupportedCommand(uint32_t threadId, std::string name)
      : Command(CommandId::ID_META_UNSUPPORTED_COMMAND, threadId), m_Name(std::move(name)) {}

  const char* GetName() const override {
    return m_Name.c_str();
  }

  // Name of the command, in the stream as its length followed by its characters.
  std::string m_Name;
};

inline uint64_t GetSize(const UnsupportedCommand& command) {
  return GetSize(command.m_Key) + GetSize(command.m_ThreadId) + sizeof(uint64_t) +
         command.m_Name.size();
}

inline void Encode(const UnsupportedCommand& command, char* dest) {
  uint64_t offset = 0;
  Encode(dest, offset, command.m_Key);
  Encode(dest, offset, command.m_ThreadId);
  Encode(dest, offset, static_cast<uint64_t>(command.m_Name.size()));
  std::memcpy(dest + offset, command.m_Name.data(), command.m_Name.size());
}

inline void Decode(DecodeCursor& src, UnsupportedCommand& command) {
  Decode(src, command.m_Key);
  Decode(src, command.m_ThreadId);
  const size_t length = DecodeCount(src, sizeof(char));
  command.m_Name.assign(src.Take(length), length);
}

using UnsupportedCommandSerializer =
    CustomCommandSerializer<UnsupportedCommand, CommandId::ID_META_UNSUPPORTED_COMMAND>;

} // namespace gits::levelzero
