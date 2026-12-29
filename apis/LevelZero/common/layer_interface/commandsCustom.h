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
#include <vector>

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

// What the host wrote to an allocation of host or shared memory, which it writes without a
// command, since the memory was last known: the bytes that changed, before the command after
// which a device may read or write the memory (see recorder/include/usmMemoryService.h).
class MemoryUpdateCommand : public Command {
public:
  MemoryUpdateCommand() : Command(CommandId::ID_META_MEMORY_UPDATE) {}
  explicit MemoryUpdateCommand(uint32_t threadId)
      : Command(CommandId::ID_META_MEMORY_UPDATE, threadId) {}

  const char* GetName() const override {
    return "MemoryUpdateCommand";
  }

  // `Size` bytes at an offset from the start of the allocation, the next ones of m_Data. In
  // the stream as the offset, the count of the bytes and the bytes.
  struct Region {
    uint64_t Offset{};
    uint64_t Size{};
  };

  // The address of the allocation when the stream was recorded, by which the player knows
  // the allocation of the replay.
  uint64_t m_Address{};
  // In the stream as their count followed by each region.
  std::vector<Region> m_Regions;
  // The bytes of the regions, one region after another: an update may hold millions of
  // regions of a few bytes, which share one allocation.
  std::vector<uint8_t> m_Data;
};

inline uint64_t GetSize(const MemoryUpdateCommand& command) {
  return GetSize(command.m_Key) + GetSize(command.m_ThreadId) + GetSize(command.m_Address) +
         sizeof(uint64_t) + command.m_Regions.size() * 2 * sizeof(uint64_t) + command.m_Data.size();
}

inline void Encode(const MemoryUpdateCommand& command, char* dest) {
  uint64_t offset = 0;
  Encode(dest, offset, command.m_Key);
  Encode(dest, offset, command.m_ThreadId);
  Encode(dest, offset, command.m_Address);
  Encode(dest, offset, static_cast<uint64_t>(command.m_Regions.size()));
  const uint8_t* data = command.m_Data.data();
  for (const auto& region : command.m_Regions) {
    Encode(dest, offset, region.Offset);
    Encode(dest, offset, region.Size);
    if (region.Size != 0) {
      std::memcpy(dest + offset, data, region.Size);
      offset += region.Size;
      data += region.Size;
    }
  }
}

inline void Decode(DecodeCursor& src, MemoryUpdateCommand& command) {
  Decode(src, command.m_Key);
  Decode(src, command.m_ThreadId);
  Decode(src, command.m_Address);
  constexpr size_t HEADER_SIZE = 2 * sizeof(uint64_t);
  command.m_Regions.resize(DecodeCount(src, HEADER_SIZE));
  // Validate the interleaved headers and data before allocating a single buffer for the bytes.
  auto regions = src;
  size_t bytes = 0;
  for (auto& region : command.m_Regions) {
    Decode(src, region.Offset);
    Decode(src, region.Size);
    src.Take(region.Size);
    bytes += region.Size;
  }
  command.m_Data.resize(bytes);
  uint8_t* data = command.m_Data.data();
  for (const auto& region : command.m_Regions) {
    regions.Take(HEADER_SIZE);
    if (region.Size != 0) {
      std::memcpy(data, regions.Take(region.Size), region.Size);
      data += region.Size;
    }
  }
}

using MemoryUpdateCommandSerializer =
    CustomCommandSerializer<MemoryUpdateCommand, CommandId::ID_META_MEMORY_UPDATE>;

// Where a potentially blocking submission returned to the application. The player waits for
// the call here, after replaying any intervening commands from other threads.
class BlockingCallReturnedCommand : public Command {
public:
  BlockingCallReturnedCommand() : Command(CommandId::ID_META_BLOCKING_CALL_RETURNED) {}
  BlockingCallReturnedCommand(uint32_t threadId, uint64_t callKey)
      : Command(CommandId::ID_META_BLOCKING_CALL_RETURNED, threadId), m_CallKey(callKey) {}

  const char* GetName() const override {
    return "BlockingCallReturnedCommand";
  }

  // The key of the call, of the same thread, that returned.
  uint64_t m_CallKey{};
};

inline uint64_t GetSize(const BlockingCallReturnedCommand& command) {
  return GetSize(command.m_Key) + GetSize(command.m_ThreadId) + GetSize(command.m_CallKey);
}

inline void Encode(const BlockingCallReturnedCommand& command, char* dest) {
  uint64_t offset = 0;
  Encode(dest, offset, command.m_Key);
  Encode(dest, offset, command.m_ThreadId);
  Encode(dest, offset, command.m_CallKey);
}

inline void Decode(DecodeCursor& src, BlockingCallReturnedCommand& command) {
  Decode(src, command.m_Key);
  Decode(src, command.m_ThreadId);
  Decode(src, command.m_CallKey);
}

using BlockingCallReturnedCommandSerializer =
    CustomCommandSerializer<BlockingCallReturnedCommand, CommandId::ID_META_BLOCKING_CALL_RETURNED>;

} // namespace gits::levelzero
